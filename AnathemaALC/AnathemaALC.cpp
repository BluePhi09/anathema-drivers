/* AnathemaALC: a macOS driver for the Qualcomm Atheros AR816x/AR817x gigabit and fast Ethernet controllers (AR8161,
 * AR8162, AR8171, AR8172) and the Killer E2200/E2400/E2500 built on them, ported from FreeBSD's alc(4).
 *
 * The hardware code below follows FreeBSD's sys/dev/alc/if_alc.c and if_alcvar.h (the AR816x paths), and the link
 * handling follows FreeBSD's sys/dev/mii/atphy.c, which alc(4) attaches to the chip's PHY; if_alcreg.h (alc/) is
 * FreeBSD's register header, unmodified. Functions carried over keep their FreeBSD names. FreeBSD source:
 * https://github.com/freebsd/freebsd-src commit 6f20030f51e890ae2bf653ec420bb57d91e2bcaa (2026-12-15).
 * The IOKit side (attach, DMA blocks, interrupts, the output queue, media) follows AnathemaGbE.
 *
 * if_alc.c, if_alcvar.h:
 *
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2009, Pyun YongHyeon <yongari@FreeBSD.org>
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice unmodified, this list of conditions, and the following
 *    disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 *
 * atphy.c, atphyreg.h:
 *
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2008, Pyun YongHyeon <yongari@FreeBSD.org>
 * All rights reserved.
 *
 * (the same two conditions and disclaimer as above)
 *
 * Differences from FreeBSD, to keep the first version simple:
 * - the AR816x/AR817x family only (FreeBSD's alc(4) also drives the older AR813x/AR815x L1C/L2C parts, whose paths
 *   are left out here because nothing could test them)
 * - frames are copied through preallocated, physically contiguous buffers (2 KB per descriptor) instead of mapping
 *   mbufs for DMA; received frames longer than one buffer are reassembled from the chip's RFD fragments as in alc_rxeof
 * - TX IPv4 header/TCP/UDP checksum offload as FreeBSD enables it for the AR816x; no TSO, no VLAN tag offload, no
 *   jumbo MTU, no Wake on LAN or sleep/wake
 * - miibus and atphy are replaced by the few PHY routines alc(4) needs from them (atphy_reset, atphy_setmedia,
 *   atphy_status, the MII_TICK autonegotiation watchdog)
 * - the interrupt is re-enabled by writing 0 to INTR_STATUS (FreeBSD writes 0x7FFFFFFF, which also clears causes that
 *   arrived after the last check), so a frame that comes in at that moment still raises an interrupt
 * - TX completions are reclaimed in the interrupt handler as well as in the one-second tick */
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
#include <sys/errno.h>
#include <sys/kpi_mbuf.h>
#include <net/kpi_interface.h>
#include <libkern/OSByteOrder.h>

#ifndef BIT
#define BIT(n) (1u << (n))
#endif
#include "alc/if_alcreg.h"
#include "../shared/anx_off.h"
#include "../shared/dma_low.h"
#include "../shared/net_card.h"
#include "../shared/pci_again.h"
#include "../shared/pci_back.h"
#include "../shared/pci_keep.h"
#include "../shared/pci_quiet.h"
#include "../shared/rx_watch.h"
#include "../shared/tx_watch.h"

#define LOG(fmt, ...) IOLog("AnathemaALC: " fmt "\n", ##__VA_ARGS__)

/* ---- if_alcvar.h (the parts used here) */

#define ALC_TX_RING_CNT     256
#define ALC_RX_RING_CNT     256
#define ALC_RR_RING_CNT     ALC_RX_RING_CNT
#define ALC_DESC_INC(x, y)  ((x) = ((x) + 1) % (y))
#define ALC_TX_RING_SZ      (sizeof(struct tx_desc) * ALC_TX_RING_CNT)
#define ALC_RX_RING_SZ      (sizeof(struct rx_desc) * ALC_RX_RING_CNT)
#define ALC_RR_RING_SZ      (sizeof(struct rx_rdesc) * ALC_RR_RING_CNT)
#define ALC_CMB_SZ          (sizeof(struct cmb))
#define ALC_SMB_SZ          (sizeof(struct smb))
#define ALC_PROC_DEFAULT    (ALC_RX_RING_CNT / 4)

#define ALC_FLAG_PCIE           0x0001
#define ALC_FLAG_MSI            0x0004
#define ALC_FLAG_MSIX           0x0008
#define ALC_FLAG_FASTETHER      0x0020
#define ALC_FLAG_JUMBO          0x0040
#define ALC_FLAG_CMB_BUG        0x0100
#define ALC_FLAG_SMB_BUG        0x0200
#define ALC_FLAG_AR816X_FAMILY  0x2000
#define ALC_FLAG_LINK_WAR       0x4000
#define ALC_FLAG_E2X00          0x8000
#define ALC_FLAG_LINK           0x10000

#define ALC_RESET_TIMEOUT   100
#define ALC_TIMEOUT         1000
#define ALC_PHY_TIMEOUT     10000

#define ALC_ADDR_LO(x)      ((uint64_t)(x) & 0xFFFFFFFF)
#define ALC_ADDR_HI(x)      ((uint64_t)(x) >> 32)

#define VENDORID_ATHEROS_L1 0x1969

/* ---- IEEE 802.3 clause 22 PHY registers and the Atheros PHY's specific ones (atphyreg.h) */

#define MII_BMCR        0x00
#define  BMCR_RESET     0x8000
#define  BMCR_S100      0x2000
#define  BMCR_AUTOEN    0x1000
#define  BMCR_PDOWN     0x0800
#define  BMCR_ISO       0x0400
#define  BMCR_STARTNEG  0x0200
#define  BMCR_FDX       0x0100
#define  BMCR_S10       0x0000
#define MII_BMSR        0x01
#define  BMSR_LINK      0x0004
#define MII_ANAR        0x04
#define  ANAR_PAUSE_ASYM    0x0800
#define  ANAR_PAUSE_SYM     0x0400
#define  ANAR_PAUSE_TOWARDS (ANAR_PAUSE_ASYM | ANAR_PAUSE_SYM)
#define  ANAR_TX_FD     0x0100
#define  ANAR_TX        0x0080
#define  ANAR_10_FD     0x0040
#define  ANAR_10        0x0020
#define  ANAR_CSMA      0x0001
#define MII_ANLPAR      0x05
#define MII_100T2CR     0x09        /* 1000BASE-T control */
#define  GTCR_ADV_1000TFDX  0x0200
#define  GTCR_ADV_1000THDX  0x0100
#define ATPHY_SCR       0x10
#define  ATPHY_SCR_POLARITY_REVERSAL    0x0002
#define  ATPHY_SCR_MAC_PDOWN            0x0008
#define  ATPHY_SCR_AUTO_X_MODE          0x0060
#define  ATPHY_SCR_ASSERT_CRS_ON_TX     0x0800
#define ATPHY_SSR       0x11
#define  ATPHY_SSR_SPD_DPLX_RESOLVED    0x0800
#define  ATPHY_SSR_DUPLEX               0x2000
#define  ATPHY_SSR_SPEED_MASK           0xC000
#define  ATPHY_SSR_10MBS                0x0000
#define  ATPHY_SSR_100MBS               0x4000
#define  ATPHY_SSR_1000MBS              0x8000

/* PCI Express capability: device control (pcireg.h) */
#define PCIER_DEVICE_CTL            0x08
#define PCIEM_CTL_MAX_PAYLOAD       0x00e0
#define PCIEM_CTL_MAX_READ_REQUEST  0x7000

#define MII_ANEGTICKS       5
#define MII_ANEGTICKS_GIGE  17

#define ETHER_ADDR_LEN  6
#define ETHER_HDR_LEN   14
#define ETHER_CRC_LEN   4
#define ETHERTYPE_VLAN  0x8100

enum { kBufSize = 2048, kMaxFrame = 1518, kMaxRxFrame = 9 * 1024, kMaxMulticast = 64 };

/* media the driver selects (atphy's IFM_* subtypes) */
enum Media { kMediaNone = 0, kMediaAuto, kMedia10, kMedia100, kMedia1000 };

struct alc_ident {
    uint16_t deviceid;
    uint32_t max_framelen;
    const char *name;
};

/* alc_ident_table, the AR816x/AR817x rows */
static const struct alc_ident alc_ident_table[] = {
    { DEVICEID_ATHEROS_AR8161, 9 * 1024, "Atheros AR8161 PCIe Gigabit Ethernet" },
    { DEVICEID_ATHEROS_AR8162, 9 * 1024, "Atheros AR8162 PCIe Fast Ethernet" },
    { DEVICEID_ATHEROS_AR8171, 9 * 1024, "Atheros AR8171 PCIe Gigabit Ethernet" },
    { DEVICEID_ATHEROS_AR8172, 9 * 1024, "Atheros AR8172 PCIe Fast Ethernet" },
    { DEVICEID_ATHEROS_E2200, 9 * 1024, "Killer E2200 Gigabit Ethernet" },
    { DEVICEID_ATHEROS_E2400, 9 * 1024, "Killer E2400 Gigabit Ethernet" },
    { DEVICEID_ATHEROS_E2500, 9 * 1024, "Killer E2500 Gigabit Ethernet" },
};

/* a physically contiguous, device-visible block */
struct DmaBlock {
    IOBufferMemoryDescriptor *md;
    IODMACommand *cmd;
    uint8_t *va;
    uint64_t pa;
};

/* struct alc_softc, the hardware state FreeBSD keeps (rings are DmaBlocks here) */
struct alc_softc {
    volatile uint8_t *alc_res;
    const struct alc_ident *alc_ident;
    int alc_rev;
    int alc_chip_rev;
    int alc_phyaddr;
    uint8_t alc_eaddr[ETHER_ADDR_LEN];
    uint32_t alc_dma_rd_burst;
    uint32_t alc_dma_wr_burst;
    uint32_t alc_rcb;
    int alc_expcap;
    int alc_flags;
    int alc_process_limit;
    int alc_morework;
    int alc_int_rx_mod;
    int alc_int_tx_mod;
    int alc_buf_size;
    bool alc_running;       /* IFF_DRV_RUNNING */
    struct AnaCard alc_card;
    int alc_waitfails;      /* waits this call that ended without an answer */
    bool alc_waitsaid;      /* one of them is in the log */

    /* alc_ring_data */
    struct tx_desc *alc_tx_ring;
    uint64_t alc_tx_ring_paddr;
    struct rx_desc *alc_rx_ring;
    uint64_t alc_rx_ring_paddr;
    struct rx_rdesc *alc_rr_ring;
    uint64_t alc_rr_ring_paddr;
    uint64_t alc_cmb_paddr;
    struct smb *alc_smb;
    uint64_t alc_smb_paddr;

    /* alc_chain_data */
    int alc_tx_prod;
    int alc_tx_cons;
    int alc_tx_cnt;
    int alc_rx_cons;
    int alc_rr_cons;

    /* what miibus/atphy keep: the selected and the resolved media */
    Media mii_media;
    bool mii_fdx_fixed;
    int mii_ticks;
    bool media_active;      /* IFM_ACTIVE */
    Media media_subtype;
    bool media_fdx;
    bool media_txpause, media_rxpause;
};

static const uint32_t alc_dma_burst[] = { 128, 256, 512, 1024, 2048, 4096, 0, 0 };

/* register access (if_alcvar.h) */
#define CSR_WRITE_4(sc, reg, val)   (*(volatile uint32_t *)((sc)->alc_res + (reg)) = (uint32_t)(val))
#define CSR_WRITE_2(sc, reg, val)   (*(volatile uint16_t *)((sc)->alc_res + (reg)) = (uint16_t)(val))
#define CSR_READ_2(sc, reg)         (*(volatile uint16_t *)((sc)->alc_res + (reg)))
#define CSR_READ_4(sc, reg)         (*(volatile uint32_t *)((sc)->alc_res + (reg)))
#define STEADY(sc, reg, v)          anaSteady((volatile uint32_t *)((sc)->alc_res + (reg)), v)   /* before a write back */
#define DELAY(us)                   anaWait(&sc->alc_card, us)
#define NEXT(i)                     (anaInTime(&sc->alc_card) ? (i) - 1 : 0)
#define device_printf(sc, fmt, ...) LOG(fmt, ##__VA_ARGS__)
/* a wait that ended without an answer: counted, and in the log once until the card has run well for a minute */
#define wait_failed(sc, fmt, ...) do { \
    (sc)->alc_waitfails++; \
    if (anaInTime(&(sc)->alc_card) && !(sc)->alc_waitsaid) { (sc)->alc_waitsaid = true; LOG(fmt, ##__VA_ARGS__); } \
} while (0)
/* a healthy chip answers every wait; one that misses this many in one call stands still */
#define ALC_DEAD_WAITS              3
#define ALC_IDLE_INTRS              200     /* interrupts in a row that brought nothing */

#define htole32(x) OSSwapHostToLittleInt32(x)
#define le32toh(x) OSSwapLittleToHostInt32(x)
#define htole64(x) OSSwapHostToLittleInt64(x)

/* ------------------------------------------------------------------ */
/* the start of every call that may wait: is it still there? Its revision (bits 31:16 of the master register) never changes. */
static bool alc_begin(struct alc_softc *sc, uint32_t ms) {
    sc->alc_waitfails = 0;
    if (!anaBegin(&sc->alc_card, ms)) return false;
    if (sc->alc_chip_rev && (CSR_READ_4(sc, ALC_MASTER_CFG) >> MASTER_CHIP_REV_SHIFT) != (uint32_t)sc->alc_chip_rev &&
        (CSR_READ_4(sc, ALC_MASTER_CFG) >> MASTER_CHIP_REV_SHIFT) != (uint32_t)sc->alc_chip_rev)
        sc->alc_card.gone = true;
    return !sc->alc_card.gone;
}

/* PHY access: alc_mii_readreg_816x, alc_mii_writereg_816x, alc_miidbg_*, alc_miiext_* */

static uint32_t alc_mii_readreg_816x(struct alc_softc *sc, int phy, int reg) {
    uint32_t clk, v = 0;
    int i;

    if ((sc->alc_flags & ALC_FLAG_LINK) != 0)
        clk = MDIO_CLK_25_128;
    else
        clk = MDIO_CLK_25_4;
    CSR_WRITE_4(sc, ALC_MDIO, MDIO_OP_EXECUTE | MDIO_OP_READ | MDIO_SUP_PREAMBLE | clk | MDIO_REG_ADDR(reg));
    for (i = ALC_PHY_TIMEOUT; i > 0; i = NEXT(i)) {
        DELAY(5);
        v = CSR_READ_4(sc, ALC_MDIO);
        if ((v & MDIO_OP_BUSY) == 0)
            break;
    }
    if (i == 0) {
        wait_failed(sc, "phy read timeout : %d", reg);
        return (0);
    }
    return ((v & MDIO_DATA_MASK) >> MDIO_DATA_SHIFT);
}

static uint32_t alc_mii_writereg_816x(struct alc_softc *sc, int phy, int reg, int val) {
    uint32_t clk, v;
    int i;

    if ((sc->alc_flags & ALC_FLAG_LINK) != 0)
        clk = MDIO_CLK_25_128;
    else
        clk = MDIO_CLK_25_4;
    CSR_WRITE_4(sc, ALC_MDIO, MDIO_OP_EXECUTE | MDIO_OP_WRITE | ((val & MDIO_DATA_MASK) << MDIO_DATA_SHIFT) |
        MDIO_REG_ADDR(reg) | MDIO_SUP_PREAMBLE | clk);
    for (i = ALC_PHY_TIMEOUT; i > 0; i = NEXT(i)) {
        DELAY(5);
        v = CSR_READ_4(sc, ALC_MDIO);
        if ((v & MDIO_OP_BUSY) == 0)
            break;
    }
    if (i == 0)
        wait_failed(sc, "phy write timeout : %d", reg);
    return (0);
}

static int alc_miibus_readreg(struct alc_softc *sc, int phy, int reg) {
    return ((int)alc_mii_readreg_816x(sc, phy, reg));
}

static int alc_miibus_writereg(struct alc_softc *sc, int phy, int reg, int val) {
    return ((int)alc_mii_writereg_816x(sc, phy, reg, val));
}

#define PHY_READ(sc, reg)       alc_miibus_readreg((sc), (sc)->alc_phyaddr, (reg))
#define PHY_WRITE(sc, reg, val) alc_miibus_writereg((sc), (sc)->alc_phyaddr, (reg), (val))

static uint32_t alc_miidbg_readreg(struct alc_softc *sc, int reg) {
    alc_miibus_writereg(sc, sc->alc_phyaddr, ALC_MII_DBG_ADDR, reg);
    return (alc_miibus_readreg(sc, sc->alc_phyaddr, ALC_MII_DBG_DATA));
}

static uint32_t alc_miidbg_writereg(struct alc_softc *sc, int reg, int val) {
    alc_miibus_writereg(sc, sc->alc_phyaddr, ALC_MII_DBG_ADDR, reg);
    return (alc_miibus_writereg(sc, sc->alc_phyaddr, ALC_MII_DBG_DATA, val));
}

static uint32_t alc_miiext_readreg(struct alc_softc *sc, int devaddr, int reg) {
    uint32_t clk, v = 0;
    int i;

    CSR_WRITE_4(sc, ALC_EXT_MDIO, EXT_MDIO_REG(reg) | EXT_MDIO_DEVADDR(devaddr));
    if ((sc->alc_flags & ALC_FLAG_LINK) != 0)
        clk = MDIO_CLK_25_128;
    else
        clk = MDIO_CLK_25_4;
    CSR_WRITE_4(sc, ALC_MDIO, MDIO_OP_EXECUTE | MDIO_OP_READ | MDIO_SUP_PREAMBLE | clk | MDIO_MODE_EXT);
    for (i = ALC_PHY_TIMEOUT; i > 0; i = NEXT(i)) {
        DELAY(5);
        v = CSR_READ_4(sc, ALC_MDIO);
        if ((v & MDIO_OP_BUSY) == 0)
            break;
    }
    if (i == 0) {
        wait_failed(sc, "phy ext read timeout : %d, %d", devaddr, reg);
        return (0);
    }
    return ((v & MDIO_DATA_MASK) >> MDIO_DATA_SHIFT);
}

static uint32_t alc_miiext_writereg(struct alc_softc *sc, int devaddr, int reg, int val) {
    uint32_t clk, v;
    int i;

    CSR_WRITE_4(sc, ALC_EXT_MDIO, EXT_MDIO_REG(reg) | EXT_MDIO_DEVADDR(devaddr));
    if ((sc->alc_flags & ALC_FLAG_LINK) != 0)
        clk = MDIO_CLK_25_128;
    else
        clk = MDIO_CLK_25_4;
    CSR_WRITE_4(sc, ALC_MDIO, MDIO_OP_EXECUTE | MDIO_OP_WRITE | ((val & MDIO_DATA_MASK) << MDIO_DATA_SHIFT) |
        MDIO_SUP_PREAMBLE | clk | MDIO_MODE_EXT);
    for (i = ALC_PHY_TIMEOUT; i > 0; i = NEXT(i)) {
        DELAY(5);
        v = CSR_READ_4(sc, ALC_MDIO);
        if ((v & MDIO_OP_BUSY) == 0)
            break;
    }
    if (i == 0)
        wait_failed(sc, "phy ext write timeout : %d, %d", devaddr, reg);
    return (0);
}

/* ------------------------------------------------------------------ */
/* atphy(4): the parts of the PHY driver alc(4) attaches to */

/* atphy_setmedia */
static void atphy_setmedia(struct alc_softc *sc) {
    uint16_t anar;
    bool giga = (sc->alc_flags & ALC_FLAG_FASTETHER) == 0;

    switch (sc->mii_media) {
    case kMedia10:
        anar = sc->mii_fdx_fixed ? ANAR_10_FD : ANAR_10;
        break;
    case kMedia100:
        anar = sc->mii_fdx_fixed ? ANAR_TX_FD : ANAR_TX;
        break;
    case kMedia1000:
        anar = 0;
        break;
    default:
        anar = ANAR_TX_FD | ANAR_TX | ANAR_10_FD | ANAR_10;
        break;
    }
    /* alc(4) attaches the PHY with MIIF_DOPAUSE: offer pause on autonegotiated and full-duplex media */
    if (sc->mii_media == kMediaAuto || sc->mii_fdx_fixed)
        anar |= ANAR_PAUSE_TOWARDS;
    PHY_WRITE(sc, MII_ANAR, anar | ANAR_CSMA);
    if (giga && (sc->mii_media == kMediaAuto || sc->mii_media == kMedia1000))
        PHY_WRITE(sc, MII_100T2CR, GTCR_ADV_1000TFDX | GTCR_ADV_1000THDX);
    else
        PHY_WRITE(sc, MII_100T2CR, 0);
    PHY_WRITE(sc, MII_BMCR, BMCR_RESET | BMCR_AUTOEN | BMCR_STARTNEG);
}

/* atphy_reset */
static void atphy_reset(struct alc_softc *sc) {
    uint32_t reg;
    int i;

    /* Take PHY out of power down mode. */
    PHY_WRITE(sc, 29, 0x29);
    PHY_WRITE(sc, 30, 0);

    reg = PHY_READ(sc, ATPHY_SCR);
    /* Enable automatic crossover. */
    reg |= ATPHY_SCR_AUTO_X_MODE;
    /* Disable power down. */
    reg &= ~ATPHY_SCR_MAC_PDOWN;
    /* Enable CRS on Tx. */
    reg |= ATPHY_SCR_ASSERT_CRS_ON_TX;
    /* Auto correction for reversed cable polarity. */
    reg |= ATPHY_SCR_POLARITY_REVERSAL;
    PHY_WRITE(sc, ATPHY_SCR, reg);

    /* Workaround F1 bug to reset phy. */
    atphy_setmedia(sc);

    for (i = 1000; i > 0; i = NEXT(i)) {
        DELAY(1);
        if ((PHY_READ(sc, MII_BMCR) & BMCR_RESET) == 0)
            break;
    }
}

/* mii_phy_flowstatus: pause resolution from what both ends advertise (IEEE 802.3 annex 28B) */
static void alc_flowstatus(struct alc_softc *sc) {
    uint16_t anar = PHY_READ(sc, MII_ANAR), anlpar = PHY_READ(sc, MII_ANLPAR);

    sc->media_txpause = sc->media_rxpause = false;
    if ((anar & ANAR_PAUSE_SYM) && (anlpar & ANAR_PAUSE_SYM)) {
        sc->media_txpause = sc->media_rxpause = true;
    } else if (!(anar & ANAR_PAUSE_SYM) && (anar & ANAR_PAUSE_ASYM) && (anlpar & ANAR_PAUSE_SYM) &&
               (anlpar & ANAR_PAUSE_ASYM)) {
        sc->media_txpause = true;
    } else if ((anar & ANAR_PAUSE_SYM) && (anar & ANAR_PAUSE_ASYM) && !(anlpar & ANAR_PAUSE_SYM) &&
               (anlpar & ANAR_PAUSE_ASYM)) {
        sc->media_rxpause = true;
    }
}

/* atphy_status */
static void atphy_status(struct alc_softc *sc) {
    uint32_t bmsr, bmcr, ssr;

    sc->media_active = false;
    sc->media_subtype = kMediaNone;
    sc->media_fdx = false;
    sc->media_txpause = sc->media_rxpause = false;

    bmsr = PHY_READ(sc, MII_BMSR) | PHY_READ(sc, MII_BMSR);
    if ((bmsr & BMSR_LINK) != 0)
        sc->media_active = true;

    bmcr = PHY_READ(sc, MII_BMCR);
    if ((bmcr & BMCR_ISO) != 0) {
        sc->media_active = false;
        return;
    }

    ssr = PHY_READ(sc, ATPHY_SSR);
    if ((ssr & ATPHY_SSR_SPD_DPLX_RESOLVED) == 0) {
        /* Erg, still trying, I guess... */
        return;
    }

    switch (ssr & ATPHY_SSR_SPEED_MASK) {
    case ATPHY_SSR_1000MBS:
        sc->media_subtype = kMedia1000;
        sc->mii_ticks = 0;
        break;
    case ATPHY_SSR_100MBS:
        sc->media_subtype = kMedia100;
        sc->mii_ticks = 0;
        break;
    case ATPHY_SSR_10MBS:
        sc->media_subtype = kMedia10;
        sc->mii_ticks = 0;
        break;
    default:
        return;
    }

    if ((ssr & ATPHY_SSR_DUPLEX) != 0) {
        sc->media_fdx = true;
        alc_flowstatus(sc);
    }
}

/* ------------------------------------------------------------------ */
/* Station address: alc_get_macaddr_816x, alc_get_macaddr_par */

static void alc_get_macaddr_par(struct alc_softc *sc) {
    uint32_t ea[2];

    ea[0] = CSR_READ_4(sc, ALC_PAR0);
    ea[1] = CSR_READ_4(sc, ALC_PAR1);
    sc->alc_eaddr[0] = (ea[1] >> 8) & 0xFF;
    sc->alc_eaddr[1] = (ea[1] >> 0) & 0xFF;
    sc->alc_eaddr[2] = (ea[0] >> 24) & 0xFF;
    sc->alc_eaddr[3] = (ea[0] >> 16) & 0xFF;
    sc->alc_eaddr[4] = (ea[0] >> 8) & 0xFF;
    sc->alc_eaddr[5] = (ea[0] >> 0) & 0xFF;
}

static void alc_get_macaddr_816x(struct alc_softc *sc) {
    uint32_t reg;
    int i, reloaded;

    reloaded = 0;
    /* Try to reload station address via TWSI. */
    for (i = 100; i > 0; i = NEXT(i)) {
        reg = CSR_READ_4(sc, ALC_SLD);
        if ((reg & (SLD_PROGRESS | SLD_START)) == 0)
            break;
        DELAY(1000);
    }
    if (i != 0 && STEADY(sc, ALC_SLD, &reg)) {
        CSR_WRITE_4(sc, ALC_SLD, reg | SLD_START);
        for (i = 100; i > 0; i = NEXT(i)) {
            DELAY(1000);
            reg = CSR_READ_4(sc, ALC_SLD);
            if ((reg & SLD_START) == 0)
                break;
        }
        if (i != 0)
            reloaded++;
        else
            wait_failed(sc, "reloading station address via TWSI timed out!");
    }

    /* Try to reload station address from EEPROM or FLASH. */
    if (reloaded == 0) {
        reg = CSR_READ_4(sc, ALC_EEPROM_LD);
        if ((reg & (EEPROM_LD_EEPROM_EXIST | EEPROM_LD_FLASH_EXIST)) != 0) {
            for (i = 100; i > 0; i = NEXT(i)) {
                reg = CSR_READ_4(sc, ALC_EEPROM_LD);
                if ((reg & (EEPROM_LD_PROGRESS | EEPROM_LD_START)) == 0)
                    break;
                DELAY(1000);
            }
            if (i != 0 && STEADY(sc, ALC_EEPROM_LD, &reg)) {
                CSR_WRITE_4(sc, ALC_EEPROM_LD, reg | EEPROM_LD_START);
                for (i = 100; i > 0; i = NEXT(i)) {
                    DELAY(1000);
                    reg = CSR_READ_4(sc, ALC_EEPROM_LD);
                    if ((reg & EEPROM_LD_START) == 0)
                        break;
                }
            } else
                wait_failed(sc, "reloading EEPROM/FLASH timed out!");
        }
    }

    alc_get_macaddr_par(sc);
}

/* ------------------------------------------------------------------ */
/* PHY reset, ASPM, PCIe: alc_phy_reset_816x, alc_phy_down, alc_aspm_816x, alc_init_pcie, alc_config_msi */

static void alc_phy_reset_816x(struct alc_softc *sc) {
    uint32_t val;

    val = CSR_READ_4(sc, ALC_GPHY_CFG);
    val &= ~(GPHY_CFG_EXT_RESET | GPHY_CFG_LED_MODE | GPHY_CFG_GATE_25M_ENB | GPHY_CFG_PHY_IDDQ |
        GPHY_CFG_PHY_PLL_ON | GPHY_CFG_PWDOWN_HW | GPHY_CFG_100AB_ENB);
    val |= GPHY_CFG_SEL_ANA_RESET;
    /* Disable PHY hibernation. */
    val &= ~(GPHY_CFG_HIB_PULSE | GPHY_CFG_HIB_EN);
    CSR_WRITE_4(sc, ALC_GPHY_CFG, val);
    DELAY(10);
    CSR_WRITE_4(sc, ALC_GPHY_CFG, val | GPHY_CFG_EXT_RESET);
    DELAY(800);

    /* Vendor PHY magic. */
    /* Disable PHY hibernation. */
    alc_miidbg_writereg(sc, MII_DBG_LEGCYPS, DBG_LEGCYPS_DEFAULT & ~DBG_LEGCYPS_ENB);
    alc_miidbg_writereg(sc, MII_DBG_HIBNEG, DBG_HIBNEG_DEFAULT & ~(DBG_HIBNEG_PSHIB_EN | DBG_HIBNEG_HIB_PULSE));
    alc_miidbg_writereg(sc, MII_DBG_GREENCFG, DBG_GREENCFG_DEFAULT);

    /* XXX Disable EEE. */
    val = CSR_READ_4(sc, ALC_LPI_CTL);
    val &= ~LPI_CTL_ENB;
    CSR_WRITE_4(sc, ALC_LPI_CTL, val);
    alc_miiext_writereg(sc, MII_EXT_ANEG, MII_EXT_ANEG_LOCAL_EEEADV, 0);

    /* PHY power saving. */
    alc_miidbg_writereg(sc, MII_DBG_TST10BTCFG, DBG_TST10BTCFG_DEFAULT);
    alc_miidbg_writereg(sc, MII_DBG_SRDSYSMOD, DBG_SRDSYSMOD_DEFAULT);
    alc_miidbg_writereg(sc, MII_DBG_TST100BTCFG, DBG_TST100BTCFG_DEFAULT);
    alc_miidbg_writereg(sc, MII_DBG_ANACTL, DBG_ANACTL_DEFAULT);
    val = alc_miidbg_readreg(sc, MII_DBG_GREENCFG2);
    val &= ~DBG_GREENCFG2_GATE_DFSE_EN;
    alc_miidbg_writereg(sc, MII_DBG_GREENCFG2, val);

    /* RTL8139C, 120m issue. */
    alc_miiext_writereg(sc, MII_EXT_ANEG, MII_EXT_ANEG_NLP78, ANEG_NLP78_120M_DEFAULT);
    alc_miiext_writereg(sc, MII_EXT_ANEG, MII_EXT_ANEG_S3DIG10, ANEG_S3DIG10_DEFAULT);

    if ((sc->alc_flags & ALC_FLAG_LINK_WAR) != 0) {
        /* Turn off half amplitude. */
        val = alc_miiext_readreg(sc, MII_EXT_PCS, MII_EXT_CLDCTL3);
        val |= EXT_CLDCTL3_BP_CABLE1TH_DET_GT;
        alc_miiext_writereg(sc, MII_EXT_PCS, MII_EXT_CLDCTL3, val);
        /* Turn off Green feature. */
        val = alc_miidbg_readreg(sc, MII_DBG_GREENCFG2);
        val |= DBG_GREENCFG2_BP_GREEN;
        alc_miidbg_writereg(sc, MII_DBG_GREENCFG2, val);
        /* Turn off half bias. */
        val = alc_miiext_readreg(sc, MII_EXT_PCS, MII_EXT_CLDCTL5);
        val |= EXT_CLDCTL5_BP_VD_HLFBIAS;
        alc_miiext_writereg(sc, MII_EXT_PCS, MII_EXT_CLDCTL5, val);
    }
}

static void alc_phy_down(struct alc_softc *sc) {
    uint32_t gphy;

    gphy = CSR_READ_4(sc, ALC_GPHY_CFG);
    gphy &= ~(GPHY_CFG_EXT_RESET | GPHY_CFG_LED_MODE | GPHY_CFG_100AB_ENB | GPHY_CFG_PHY_PLL_ON);
    gphy |= GPHY_CFG_HIB_EN | GPHY_CFG_HIB_PULSE | GPHY_CFG_SEL_ANA_RESET;
    gphy |= GPHY_CFG_PHY_IDDQ | GPHY_CFG_PWDOWN_HW;
    CSR_WRITE_4(sc, ALC_GPHY_CFG, gphy);
}

static void alc_aspm_816x(struct alc_softc *sc, int init) {
    uint32_t pmcfg;

    pmcfg = CSR_READ_4(sc, ALC_PM_CFG);
    pmcfg &= ~PM_CFG_L1_ENTRY_TIMER_816X_MASK;
    pmcfg |= PM_CFG_L1_ENTRY_TIMER_816X_DEFAULT;
    pmcfg &= ~PM_CFG_PM_REQ_TIMER_MASK;
    pmcfg |= PM_CFG_PM_REQ_TIMER_816X_DEFAULT;
    pmcfg &= ~PM_CFG_LCKDET_TIMER_MASK;
    pmcfg |= PM_CFG_LCKDET_TIMER_DEFAULT;
    pmcfg |= PM_CFG_SERDES_PD_EX_L1 | PM_CFG_CLK_SWH_L1 | PM_CFG_PCIE_RECV;
    pmcfg &= ~(PM_CFG_RX_L1_AFTER_L0S | PM_CFG_TX_L1_AFTER_L0S | PM_CFG_ASPM_L1_ENB | PM_CFG_ASPM_L0S_ENB |
        PM_CFG_SERDES_L1_ENB | PM_CFG_SERDES_PLL_L1_ENB | PM_CFG_SERDES_BUDS_RX_L1_ENB | PM_CFG_SA_DLY_ENB |
        PM_CFG_MAC_ASPM_CHK | PM_CFG_HOTRST);
    if (AR816X_REV(sc->alc_rev) <= AR816X_REV_A1 && (sc->alc_rev & 0x01) != 0)
        pmcfg |= PM_CFG_SERDES_L1_ENB | PM_CFG_SERDES_PLL_L1_ENB;
    if ((sc->alc_flags & ALC_FLAG_LINK) != 0) {
        /* Link up, enable both L0s, L1s. */
        pmcfg |= PM_CFG_ASPM_L0S_ENB | PM_CFG_ASPM_L1_ENB | PM_CFG_MAC_ASPM_CHK;
    } else {
        if (init != 0)
            pmcfg |= PM_CFG_ASPM_L0S_ENB | PM_CFG_ASPM_L1_ENB | PM_CFG_MAC_ASPM_CHK;
        else if (sc->alc_running)
            pmcfg |= PM_CFG_ASPM_L1_ENB | PM_CFG_MAC_ASPM_CHK;
    }
    CSR_WRITE_4(sc, ALC_PM_CFG, pmcfg);
}

static void alc_init_pcie(struct alc_softc *sc) {
    uint32_t val;

    /* Clear data link and flow-control protocol error. */
    val = CSR_READ_4(sc, ALC_PEX_UNC_ERR_SEV);
    val &= ~(PEX_UNC_ERR_SEV_DLP | PEX_UNC_ERR_SEV_FCP);
    CSR_WRITE_4(sc, ALC_PEX_UNC_ERR_SEV, val);

    val = CSR_READ_4(sc, ALC_PDLL_TRNS1);
    val &= ~PDLL_TRNS1_D3PLLOFF_ENB;
    CSR_WRITE_4(sc, ALC_PDLL_TRNS1, val);
    if (!STEADY(sc, ALC_MASTER_CFG, &val))   /* it also has MASTER_OTP_SEL */
        ;
    else if (AR816X_REV(sc->alc_rev) <= AR816X_REV_A1 && (sc->alc_rev & 0x01) != 0) {
        if ((val & MASTER_WAKEN_25M) == 0 || (val & MASTER_CLK_SEL_DIS) == 0) {
            val |= MASTER_WAKEN_25M | MASTER_CLK_SEL_DIS;
            CSR_WRITE_4(sc, ALC_MASTER_CFG, val);
        }
    } else {
        if ((val & MASTER_WAKEN_25M) == 0 || (val & MASTER_CLK_SEL_DIS) != 0) {
            val |= MASTER_WAKEN_25M;
            val &= ~MASTER_CLK_SEL_DIS;
            CSR_WRITE_4(sc, ALC_MASTER_CFG, val);
        }
    }
    alc_aspm_816x(sc, 1);
}

static void alc_config_msi(struct alc_softc *sc) {
    uint32_t ctl, mod;

    /*
     * It seems interrupt moderation is controlled by
     * ALC_MSI_RETRANS_TIMER register if MSI/MSIX is active.
     * Driver uses RX interrupt moderation parameter to
     * program ALC_MSI_RETRANS_TIMER register.
     */
    ctl = CSR_READ_4(sc, ALC_MSI_RETRANS_TIMER);
    ctl &= ~MSI_RETRANS_TIMER_MASK;
    ctl &= ~MSI_RETRANS_MASK_SEL_LINE;
    mod = ALC_USECS(sc->alc_int_rx_mod);
    if (mod == 0)
        mod = 1;
    ctl |= mod;
    if ((sc->alc_flags & ALC_FLAG_MSIX) != 0)
        CSR_WRITE_4(sc, ALC_MSI_RETRANS_TIMER, ctl | MSI_RETRANS_MASK_SEL_STD);
    else if ((sc->alc_flags & ALC_FLAG_MSI) != 0)
        CSR_WRITE_4(sc, ALC_MSI_RETRANS_TIMER, ctl | MSI_RETRANS_MASK_SEL_LINE);
    else
        CSR_WRITE_4(sc, ALC_MSI_RETRANS_TIMER, 0);
}

/* ------------------------------------------------------------------ */
/* MAC reset and queues: alc_osc_reset, alc_reset, alc_stop_queue, alc_start_queue, alc_stop_mac, alc_mac_config */

static void alc_osc_reset(struct alc_softc *sc) {
    uint32_t reg;

    reg = CSR_READ_4(sc, ALC_MISC3);
    reg &= ~MISC3_25M_BY_SW;
    reg |= MISC3_25M_NOTO_INTNL;
    CSR_WRITE_4(sc, ALC_MISC3, reg);

    reg = CSR_READ_4(sc, ALC_MISC);
    if (AR816X_REV(sc->alc_rev) >= AR816X_REV_B0) {
        /*
         * Restore over-current protection default value.
         * This value could be reset by MAC reset.
         */
        reg &= ~MISC_PSW_OCP_MASK;
        reg |= (MISC_PSW_OCP_DEFAULT << MISC_PSW_OCP_SHIFT);
        reg &= ~MISC_INTNLOSC_OPEN;
        CSR_WRITE_4(sc, ALC_MISC, reg);
        CSR_WRITE_4(sc, ALC_MISC, reg | MISC_INTNLOSC_OPEN);
        reg = CSR_READ_4(sc, ALC_MISC2);
        reg &= ~MISC2_CALB_START;
        CSR_WRITE_4(sc, ALC_MISC2, reg);
        CSR_WRITE_4(sc, ALC_MISC2, reg | MISC2_CALB_START);
    } else {
        reg &= ~MISC_INTNLOSC_OPEN;
        /* Disable isolate for revision A devices. */
        if (AR816X_REV(sc->alc_rev) <= AR816X_REV_A1)
            reg &= ~MISC_ISO_ENB;
        CSR_WRITE_4(sc, ALC_MISC, reg | MISC_INTNLOSC_OPEN);
        CSR_WRITE_4(sc, ALC_MISC, reg);
    }

    DELAY(20);
}

static void alc_reset(struct alc_softc *sc) {
    uint32_t pmcfg, reg;
    int i;

    pmcfg = 0;
    /* Reset workaround. */
    CSR_WRITE_4(sc, ALC_MBOX_RD0_PROD_IDX, 1);
    if (AR816X_REV(sc->alc_rev) <= AR816X_REV_A1 && (sc->alc_rev & 0x01) != 0) {
        /* Disable L0s/L1s before reset. */
        pmcfg = CSR_READ_4(sc, ALC_PM_CFG);
        if ((pmcfg & (PM_CFG_ASPM_L0S_ENB | PM_CFG_ASPM_L1_ENB)) != 0) {
            pmcfg &= ~(PM_CFG_ASPM_L0S_ENB | PM_CFG_ASPM_L1_ENB);
            CSR_WRITE_4(sc, ALC_PM_CFG, pmcfg);
        }
    }
    if (!STEADY(sc, ALC_MASTER_CFG, &reg))
        reg = 0;
    reg |= MASTER_OOB_DIS_OFF | MASTER_RESET;
    CSR_WRITE_4(sc, ALC_MASTER_CFG, reg);

    for (i = ALC_RESET_TIMEOUT; i > 0; i = NEXT(i)) {
        DELAY(10);
        if (CSR_READ_4(sc, ALC_MBOX_RD0_PROD_IDX) == 0)
            break;
    }
    if (i == 0)
        wait_failed(sc, "MAC reset timeout!");
    for (i = ALC_RESET_TIMEOUT; i > 0; i = NEXT(i)) {
        DELAY(10);
        if ((CSR_READ_4(sc, ALC_MASTER_CFG) & MASTER_RESET) == 0)
            break;
    }
    if (i == 0)
        wait_failed(sc, "master reset timeout!");

    for (i = ALC_RESET_TIMEOUT; i > 0; i = NEXT(i)) {
        reg = CSR_READ_4(sc, ALC_IDLE_STATUS);
        if ((reg & (IDLE_STATUS_RXMAC | IDLE_STATUS_TXMAC | IDLE_STATUS_RXQ | IDLE_STATUS_TXQ)) == 0)
            break;
        DELAY(10);
    }
    if (i == 0)
        wait_failed(sc, "reset timeout(0x%08x)!", reg);

    if (AR816X_REV(sc->alc_rev) <= AR816X_REV_A1 && (sc->alc_rev & 0x01) != 0) {
        if (STEADY(sc, ALC_MASTER_CFG, &reg))
            CSR_WRITE_4(sc, ALC_MASTER_CFG, reg | MASTER_CLK_SEL_DIS);
        /* Restore L0s/L1s config. */
        if ((pmcfg & (PM_CFG_ASPM_L0S_ENB | PM_CFG_ASPM_L1_ENB)) != 0)
            CSR_WRITE_4(sc, ALC_PM_CFG, pmcfg);
    }

    alc_osc_reset(sc);
    reg = CSR_READ_4(sc, ALC_MISC3);
    reg &= ~MISC3_25M_BY_SW;
    reg |= MISC3_25M_NOTO_INTNL;
    CSR_WRITE_4(sc, ALC_MISC3, reg);
    reg = CSR_READ_4(sc, ALC_MISC);
    reg &= ~MISC_INTNLOSC_OPEN;
    if (AR816X_REV(sc->alc_rev) <= AR816X_REV_A1)
        reg &= ~MISC_ISO_ENB;
    CSR_WRITE_4(sc, ALC_MISC, reg);
    DELAY(20);
    CSR_WRITE_4(sc, ALC_SERDES_LOCK,
        CSR_READ_4(sc, ALC_SERDES_LOCK) | SERDES_MAC_CLK_SLOWDOWN | SERDES_PHY_CLK_SLOWDOWN);
}

static void alc_stop_queue(struct alc_softc *sc) {
    uint32_t reg;
    int i;

    /* Disable RxQ. */
    reg = CSR_READ_4(sc, ALC_RXQ_CFG);
    if ((reg & RXQ_CFG_QUEUE0_ENB) != 0) {
        reg &= ~RXQ_CFG_QUEUE0_ENB;
        CSR_WRITE_4(sc, ALC_RXQ_CFG, reg);
    }
    /* Disable TxQ. */
    reg = CSR_READ_4(sc, ALC_TXQ_CFG);
    if ((reg & TXQ_CFG_ENB) != 0) {
        reg &= ~TXQ_CFG_ENB;
        CSR_WRITE_4(sc, ALC_TXQ_CFG, reg);
    }
    DELAY(40);
    for (i = ALC_TIMEOUT; i > 0; i = NEXT(i)) {
        reg = CSR_READ_4(sc, ALC_IDLE_STATUS);
        if ((reg & (IDLE_STATUS_RXQ | IDLE_STATUS_TXQ)) == 0)
            break;
        DELAY(10);
    }
    if (i == 0)
        wait_failed(sc, "could not disable RxQ/TxQ (0x%08x)!", reg);
}

static void alc_start_queue(struct alc_softc *sc) {
    uint32_t cfg;

    /* Enable RxQ. */
    cfg = CSR_READ_4(sc, ALC_RXQ_CFG);
    cfg |= RXQ_CFG_QUEUE0_ENB;
    CSR_WRITE_4(sc, ALC_RXQ_CFG, cfg);
    /* Enable TxQ. */
    cfg = CSR_READ_4(sc, ALC_TXQ_CFG);
    cfg |= TXQ_CFG_ENB;
    CSR_WRITE_4(sc, ALC_TXQ_CFG, cfg);
}

static void alc_stop_mac(struct alc_softc *sc) {
    uint32_t reg;
    int i;

    alc_stop_queue(sc);
    /* Disable Rx/Tx MAC. */
    reg = CSR_READ_4(sc, ALC_MAC_CFG);
    if ((reg & (MAC_CFG_TX_ENB | MAC_CFG_RX_ENB)) != 0) {
        reg &= ~(MAC_CFG_TX_ENB | MAC_CFG_RX_ENB);
        CSR_WRITE_4(sc, ALC_MAC_CFG, reg);
    }
    for (i = ALC_TIMEOUT; i > 0; i = NEXT(i)) {
        reg = CSR_READ_4(sc, ALC_IDLE_STATUS);
        if ((reg & (IDLE_STATUS_RXMAC | IDLE_STATUS_TXMAC)) == 0)
            break;
        DELAY(10);
    }
    if (i == 0)
        wait_failed(sc, "could not disable Rx/Tx MAC(0x%08x)!", reg);
}

static void alc_mac_config(struct alc_softc *sc) {
    uint32_t reg;

    reg = CSR_READ_4(sc, ALC_MAC_CFG);
    reg &= ~(MAC_CFG_FULL_DUPLEX | MAC_CFG_TX_FC | MAC_CFG_RX_FC | MAC_CFG_SPEED_MASK);
    reg |= MAC_CFG_HASH_ALG_CRC32 | MAC_CFG_SPEED_MODE_SW;
    /* Reprogram MAC with resolved speed/duplex. */
    switch (sc->media_subtype) {
    case kMedia10:
    case kMedia100:
        reg |= MAC_CFG_SPEED_10_100;
        break;
    case kMedia1000:
        reg |= MAC_CFG_SPEED_1000;
        break;
    default:
        break;
    }
    if (sc->media_fdx) {
        reg |= MAC_CFG_FULL_DUPLEX;
        if (sc->media_txpause)
            reg |= MAC_CFG_TX_FC;
        if (sc->media_rxpause)
            reg |= MAC_CFG_RX_FC;
    }
    CSR_WRITE_4(sc, ALC_MAC_CFG, reg);
}

/* alc_miibus_statchg: program the MAC for what the PHY resolved */
static void alc_miibus_statchg(struct alc_softc *sc) {
    uint32_t reg;

    if (!sc->alc_running)
        return;

    sc->alc_flags &= ~ALC_FLAG_LINK;
    if (sc->media_active) {
        switch (sc->media_subtype) {
        case kMedia10:
        case kMedia100:
            sc->alc_flags |= ALC_FLAG_LINK;
            break;
        case kMedia1000:
            if ((sc->alc_flags & ALC_FLAG_FASTETHER) == 0)
                sc->alc_flags |= ALC_FLAG_LINK;
            break;
        default:
            break;
        }
    }
    /* Stop Rx/Tx MACs. */
    alc_stop_mac(sc);

    /* Program MACs with resolved speed/duplex/flow-control. */
    if ((sc->alc_flags & ALC_FLAG_LINK) != 0) {
        alc_start_queue(sc);
        alc_mac_config(sc);
        /* Re-enable Tx/Rx MACs. */
        reg = CSR_READ_4(sc, ALC_MAC_CFG);
        reg |= MAC_CFG_TX_ENB | MAC_CFG_RX_ENB;
        CSR_WRITE_4(sc, ALC_MAC_CFG, reg);
    }
    alc_aspm_816x(sc, 0);
    /* alc_dsp_fixup returns at once for the AR816x family */
}

/* ------------------------------------------------------------------ */
/* Statistics: alc_stats_clear, alc_stats_update (the MIB register path FreeBSD uses, ALC_FLAG_SMB_BUG) */

static void alc_stats_clear(struct alc_softc *sc) {
    uint32_t i;

    for (i = 0; i <= offsetof(struct smb, rx_pkts_filtered); i += sizeof(uint32_t))
        (void)CSR_READ_4(sc, ALC_RX_MIB_BASE + i);
    for (i = 0; i <= offsetof(struct smb, tx_mcast_bytes) - offsetof(struct smb, tx_frames); i += sizeof(uint32_t))
        (void)CSR_READ_4(sc, ALC_TX_MIB_BASE + i);
}

/* reads (and so clears) the MIB counters into sb */
static void alc_stats_update(struct alc_softc *sc, struct smb *sb) {
    uint32_t *reg;
    uint32_t i;

    for (reg = &sb->rx_frames, i = 0; reg <= &sb->rx_pkts_filtered; reg++) {
        *reg = CSR_READ_4(sc, ALC_RX_MIB_BASE + i);
        i += sizeof(uint32_t);
    }
    for (reg = &sb->tx_frames, i = 0; reg <= &sb->tx_mcast_bytes; reg++) {
        *reg = CSR_READ_4(sc, ALC_TX_MIB_BASE + i);
        i += sizeof(uint32_t);
    }
}

/* ------------------------------------------------------------------ */
/* Receive filter: ether_crc32_be (FreeBSD net/if_ethersubr.c), alc_rxfilter, alc_rxvlan */

static uint32_t ether_crc32_be(const uint8_t *buf, size_t len) {
    uint32_t crc = 0xffffffff, carry;
    for (size_t i = 0; i < len; i++) {
        uint8_t data = buf[i];
        for (int bit = 0; bit < 8; bit++, data >>= 1) {
            carry = ((crc & 0x80000000) ? 1 : 0) ^ (data & 0x01);
            crc <<= 1;
            if (carry)
                crc = (crc ^ 0x04c11db6) | carry;
        }
    }
    return crc;
}

static void alc_rxfilter(struct alc_softc *sc, bool promisc, bool allmulti, const uint32_t mchash_in[2]) {
    uint32_t mchash[2];
    uint32_t rxcfg;

    rxcfg = CSR_READ_4(sc, ALC_MAC_CFG);
    rxcfg &= ~(MAC_CFG_ALLMULTI | MAC_CFG_BCAST | MAC_CFG_PROMISC);
    rxcfg |= MAC_CFG_BCAST;
    if (promisc || allmulti) {
        if (promisc)
            rxcfg |= MAC_CFG_PROMISC;
        if (allmulti)
            rxcfg |= MAC_CFG_ALLMULTI;
        mchash[0] = 0xFFFFFFFF;
        mchash[1] = 0xFFFFFFFF;
    } else {
        mchash[0] = mchash_in[0];
        mchash[1] = mchash_in[1];
    }
    CSR_WRITE_4(sc, ALC_MAR0, mchash[0]);
    CSR_WRITE_4(sc, ALC_MAR1, mchash[1]);
    CSR_WRITE_4(sc, ALC_MAC_CFG, rxcfg);
}

/* VLAN tags stay in the frame: macOS does its VLANs in software here */
static void alc_rxvlan(struct alc_softc *sc) {
    uint32_t reg;

    reg = CSR_READ_4(sc, ALC_MAC_CFG);
    reg &= ~MAC_CFG_VLAN_TAG_STRIP;
    CSR_WRITE_4(sc, ALC_MAC_CFG, reg);
}

/* ------------------------------------------------------------------ */
/* The IOKit driver */

class AnathemaALC : public IOEthernetController {
    OSDeclareDefaultStructors(AnathemaALC)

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
    IOMemoryMap *map;
    struct alc_softc sc_;
    struct alc_softc *sc;

    IOWorkLoop *workLoop;
    IOFilterInterruptEventSource *irq;
    IOTimerEventSource *timer;
    IOEthernetInterface *netif;
    IOOutputQueue *queue;
    IONetworkStats *stats;
    OSDictionary *media;
    const IONetworkMedium *mediumAuto, *medium10h, *medium10f, *medium100h, *medium100f, *medium1000;

    DmaBlock txRing, rxRing, rrRing, cmbBlk, smbBlk, txBuf, rxBuf;
    IOEthernetAddress macAddr;
    uint32_t mchash[2];
    bool promisc, allMulti, asleep;
    AnaTxWatch txWatch;   /* in place of alc_watchdog_timer */
    bool linkReported;
    bool enabled, lost, cold;     /* lost: said in the log; cold: the chip lost its power since it was set up */
    int idleIntrs;
    AnaPCIBack back;
    AnaRxWatch rxWatch;
    int dryAt;                  /* second(): where we waited while the card had no buffer left, or -1 */
    const char *intrName;

    bool allocDma(DmaBlock &b, size_t bytes);
    void freeDma(DmaBlock &b);
    AnaKeep keep;                 /* the card didn't confirm its end: rings and buffers stay */
    bool setupInterrupt(IOService *provider);

    void alc_init_tx_ring();
    void alc_init_rx_ring();
    void alc_init_rr_ring();
    bool alc_init_locked();
    void fault(const char *why);
    void recover();
    void second();
    void txDone() { if (queue && sc->alc_tx_cnt + 1 < ALC_TX_RING_CNT - 3) queue->service(IOBasicOutputQueue::kServiceAsync); }
    void alc_stop();
    void alc_mediachange();
    void alc_mii_tick();
    int alc_txeof();
    int alc_rxintr(int count, int *served);
    void alc_rxeof(struct rx_rdesc *rrd, uint32_t *queued, uint32_t *bytes, uint32_t *errs);
    void alc_watchdog();
    void alc_update_stats();
    void reportLink();
    void writeStationAddress();
    bool takesWrites();
    void writeFilter() { if (sc->alc_running) alc_rxfilter(sc, promisc, allMulti, mchash); }

    bool interruptFilter(IOFilterInterruptEventSource *src);
    void interrupt(IOInterruptEventSource *src, int count);
    void tick(IOTimerEventSource *src);
};

#define super IOEthernetController
OSDefineMetaClassAndStructors(AnathemaALC, IOEthernetController)

bool AnathemaALC::allocDma(DmaBlock &b, size_t bytes) {
    /* below 4 GiB: the rings share one high-address register (alc_check_boundary), and buffers can then never
     * cross a 4 GiB line either */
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

void AnathemaALC::freeDma(DmaBlock &b) {
    if (anaKept(&keep, b.cmd, b.md)) { b.cmd = NULL; b.md = NULL; }
    if (b.cmd) { b.cmd->clearMemoryDescriptor(); b.cmd->release(); b.cmd = NULL; }
    if (b.md) { b.md->complete(); b.md->release(); b.md = NULL; }
    b.va = NULL;
}

/* ---- rings: alc_init_tx_ring, alc_init_rx_ring, alc_init_rr_ring */

void AnathemaALC::alc_init_tx_ring() {
    sc->alc_tx_prod = 0;
    sc->alc_tx_cons = 0;
    sc->alc_tx_cnt = 0;
    bzero(sc->alc_tx_ring, ALC_TX_RING_SZ);
}

/* the buffers never move here, so alc_newbuf is just the fixed address of each slot */
void AnathemaALC::alc_init_rx_ring() {
    sc->alc_rx_cons = ALC_RX_RING_CNT - 1;
    sc->alc_morework = 0;
    bzero(sc->alc_rx_ring, ALC_RX_RING_SZ);
    for (int i = 0; i < ALC_RX_RING_CNT; i++)
        sc->alc_rx_ring[i].addr = htole64(rxBuf.pa + (uint64_t)i * kBufSize);
    __sync_synchronize();
    /* Let controller know availability of new Rx buffers. */
    CSR_WRITE_4(sc, ALC_MBOX_RD0_PROD_IDX, sc->alc_rx_cons);
}

void AnathemaALC::alc_init_rr_ring() {
    sc->alc_rr_cons = 0;
    bzero(sc->alc_rr_ring, ALC_RR_RING_SZ);
}

void AnathemaALC::writeStationAddress() {
    const uint8_t *eaddr = macAddr.bytes;
    CSR_WRITE_4(sc, ALC_PAR0, (uint32_t)eaddr[2] << 24 | eaddr[3] << 16 | eaddr[4] << 8 | eaddr[5]);
    CSR_WRITE_4(sc, ALC_PAR1, eaddr[0] << 8 | eaddr[1]);
}

/* Does a write reach the chip? One that stands still answers reads, with what it held before: often our own address already,
 * so something else first. */
bool AnathemaALC::takesWrites() {
    uint32_t want = CSR_READ_4(sc, ALC_PAR0) ^ 0xffffffff;
    CSR_WRITE_4(sc, ALC_PAR0, want);
    bool takes = CSR_READ_4(sc, ALC_PAR0) == want;
    writeStationAddress();
    const uint8_t *a = macAddr.bytes;
    return takes && CSR_READ_4(sc, ALC_PAR0) == ((uint32_t)a[2] << 24 | (uint32_t)a[3] << 16 | (uint32_t)a[4] << 8 | a[5]);
}

/* alc_init_locked, the AR816x paths */
bool AnathemaALC::alc_init_locked() {
    uint64_t paddr;
    uint32_t reg;

    if (sc->alc_running) return true;
    if (!alc_begin(sc, 1000)) { anaPCIQuiet(pci); return false; }
    /* Cancel any pending I/O. */
    alc_stop();
    if (cold) {     /* all that start() set up besides */
        alc_init_pcie(sc);
        alc_phy_reset_816x(sc);
        alc_config_msi(sc);
    }
    /* Reset the chip to a known state. */
    alc_reset(sc);

    /* Initialize Rx descriptors. */
    alc_init_rx_ring();
    alc_init_rr_ring();
    alc_init_tx_ring();
    bzero(cmbBlk.va, ALC_CMB_SZ);       /* alc_init_cmb */
    bzero(smbBlk.va, ALC_SMB_SZ);       /* alc_init_smb */

    /* Enable all clocks. */
    CSR_WRITE_4(sc, ALC_CLK_GATING_CFG, CLK_GATING_DMAW_ENB | CLK_GATING_DMAR_ENB | CLK_GATING_TXQ_ENB |
        CLK_GATING_RXQ_ENB | CLK_GATING_TXMAC_ENB | CLK_GATING_RXMAC_ENB);
    if (AR816X_REV(sc->alc_rev) >= AR816X_REV_B0)
        CSR_WRITE_4(sc, ALC_IDLE_DECISN_TIMER, IDLE_DECISN_TIMER_DEFAULT_1MS);

    /* Reprogram the station address. */
    writeStationAddress();
    /* what we write does not arrive, or it never finished what it was asked: it must not get at our memory */
    if (sc->alc_waitfails >= ALC_DEAD_WAITS || !anaInTime(&sc->alc_card) || !takesWrites()) {
        anaPCIQuiet(pci);
        return false;
    }
    cold = false;
    /*
     * Clear WOL status and disable all WOL feature as WOL
     * would interfere Rx operation under normal environments.
     */
    (void)CSR_READ_4(sc, ALC_WOL_CFG);
    CSR_WRITE_4(sc, ALC_WOL_CFG, 0);
    /* Set Tx descriptor base addresses. */
    paddr = sc->alc_tx_ring_paddr;
    CSR_WRITE_4(sc, ALC_TX_BASE_ADDR_HI, ALC_ADDR_HI(paddr));
    CSR_WRITE_4(sc, ALC_TDL_HEAD_ADDR_LO, ALC_ADDR_LO(paddr));
    /* We don't use high priority ring. */
    CSR_WRITE_4(sc, ALC_TDH_HEAD_ADDR_LO, 0);
    /* Set Tx descriptor counter. */
    CSR_WRITE_4(sc, ALC_TD_RING_CNT, (ALC_TX_RING_CNT << TD_RING_CNT_SHIFT) & TD_RING_CNT_MASK);
    /* Set Rx descriptor base addresses. */
    paddr = sc->alc_rx_ring_paddr;
    CSR_WRITE_4(sc, ALC_RX_BASE_ADDR_HI, ALC_ADDR_HI(paddr));
    CSR_WRITE_4(sc, ALC_RD0_HEAD_ADDR_LO, ALC_ADDR_LO(paddr));
    /* Set Rx descriptor counter. */
    CSR_WRITE_4(sc, ALC_RD_RING_CNT, (ALC_RX_RING_CNT << RD_RING_CNT_SHIFT) & RD_RING_CNT_MASK);

    /*
     * Let hardware split jumbo frames into alc_max_buf_sized chunks.
     * if it do not fit the buffer size. Rx return descriptor holds
     * a counter that indicates how many fragments were made by the
     * hardware. The buffer size should be multiple of 8 bytes.
     * Since hardware has limit on the size of buffer size, always
     * use the maximum value.
     */
    sc->alc_buf_size = RX_BUF_SIZE_MAX;
    CSR_WRITE_4(sc, ALC_RX_BUF_SIZE, sc->alc_buf_size);

    paddr = sc->alc_rr_ring_paddr;
    /* Set Rx return descriptor base addresses. */
    CSR_WRITE_4(sc, ALC_RRD0_HEAD_ADDR_LO, ALC_ADDR_LO(paddr));
    /* Set Rx return descriptor counter. */
    CSR_WRITE_4(sc, ALC_RRD_RING_CNT, (ALC_RR_RING_CNT << RRD_RING_CNT_SHIFT) & RRD_RING_CNT_MASK);
    paddr = sc->alc_cmb_paddr;
    CSR_WRITE_4(sc, ALC_CMB_BASE_ADDR_LO, ALC_ADDR_LO(paddr));
    paddr = sc->alc_smb_paddr;
    CSR_WRITE_4(sc, ALC_SMB_BASE_ADDR_HI, ALC_ADDR_HI(paddr));
    CSR_WRITE_4(sc, ALC_SMB_BASE_ADDR_LO, ALC_ADDR_LO(paddr));

    /* The chip was reset and holds our ring addresses. */
    anaPCIMaster(pci, true);
    /* Tell hardware that we're ready to load DMA blocks. */
    CSR_WRITE_4(sc, ALC_DMA_BLOCK, DMA_BLOCK_LOAD);

    /* Configure interrupt moderation timer. */
    reg = ALC_USECS(sc->alc_int_rx_mod) << IM_TIMER_RX_SHIFT;
    CSR_WRITE_4(sc, ALC_IM_TIMER, reg);
    /*
     * We don't want to automatic interrupt clear as task queue
     * for the interrupt should know interrupt status.
     */
    if (!STEADY(sc, ALC_MASTER_CFG, &reg)) {
        wait_failed(sc, "master control register reads differently every time");
        return false;
    }
    reg &= ~(MASTER_IM_RX_TIMER_ENB | MASTER_IM_TX_TIMER_ENB);
    reg |= MASTER_SA_TIMER_ENB;
    if (ALC_USECS(sc->alc_int_rx_mod) != 0)
        reg |= MASTER_IM_RX_TIMER_ENB;
    CSR_WRITE_4(sc, ALC_MASTER_CFG, reg);
    /*
     * Disable interrupt re-trigger timer. We don't want automatic
     * re-triggering of un-ACKed interrupts.
     */
    CSR_WRITE_4(sc, ALC_INTR_RETRIG_TIMER, ALC_USECS(0));
    /* Configure CMB. */
    CSR_WRITE_4(sc, ALC_CMB_TD_THRESH, ALC_TX_RING_CNT / 3);
    CSR_WRITE_4(sc, ALC_CMB_TX_TIMER, ALC_USECS(sc->alc_int_tx_mod));
    /*
     * Hardware can be configured to issue SMB interrupt based
     * on programmed interval. Since there is a callout that is
     * invoked for every hz in driver we use that instead of
     * relying on periodic SMB interrupt.
     */
    CSR_WRITE_4(sc, ALC_SMB_STAT_TIMER, ALC_USECS(0));
    /* Clear MAC statistics. */
    alc_stats_clear(sc);

    /*
     * Always use maximum frame size that controller can support.
     * Otherwise received frames that has larger frame length
     * than alc(4) MTU would be silently dropped in hardware. This
     * would make path-MTU discovery hard as sender wouldn't get
     * any responses from receiver. alc(4) supports
     * multi-fragmented frames on Rx path so it has no issue on
     * assembling fragmented frames. Using maximum frame size also
     * removes the need to reinitialize hardware when interface
     * MTU configuration was changed.
     */
    CSR_WRITE_4(sc, ALC_FRAME_SIZE, sc->alc_ident->max_framelen);

    /*
     * Set TSO/checksum offload threshold. For frames that is
     * larger than this threshold, hardware wouldn't do
     * TSO/checksum offloading.
     */
    reg = (sc->alc_ident->max_framelen >> TSO_OFFLOAD_THRESH_UNIT_SHIFT) & TSO_OFFLOAD_THRESH_MASK;
    reg |= TSO_OFFLOAD_ERRLGPKT_DROP_ENB;
    CSR_WRITE_4(sc, ALC_TSO_OFFLOAD_THRESH, reg);
    /* Configure TxQ. */
    reg = (alc_dma_burst[sc->alc_dma_rd_burst] << TXQ_CFG_TX_FIFO_BURST_SHIFT) & TXQ_CFG_TX_FIFO_BURST_MASK;
    reg |= (TXQ_CFG_TD_BURST_DEFAULT << TXQ_CFG_TD_BURST_SHIFT) & TXQ_CFG_TD_BURST_MASK;
    reg |= TXQ_CFG_IP_OPTION_ENB | TXQ_CFG_8023_ENB;
    CSR_WRITE_4(sc, ALC_TXQ_CFG, reg | TXQ_CFG_ENHANCED_MODE);
    reg = (TXQ_CFG_TD_BURST_DEFAULT << HQTD_CFG_Q1_BURST_SHIFT | TXQ_CFG_TD_BURST_DEFAULT << HQTD_CFG_Q2_BURST_SHIFT |
        TXQ_CFG_TD_BURST_DEFAULT << HQTD_CFG_Q3_BURST_SHIFT | HQTD_CFG_BURST_ENB);
    CSR_WRITE_4(sc, ALC_HQTD_CFG, reg);
    reg = WRR_PRI_RESTRICT_NONE;
    reg |= (WRR_PRI_DEFAULT << WRR_PRI0_SHIFT | WRR_PRI_DEFAULT << WRR_PRI1_SHIFT |
        WRR_PRI_DEFAULT << WRR_PRI2_SHIFT | WRR_PRI_DEFAULT << WRR_PRI3_SHIFT);
    CSR_WRITE_4(sc, ALC_WRR, reg);

    /*
     * Configure flow control parameters.
     * XON  : 80% of Rx FIFO
     * XOFF : 30% of Rx FIFO
     */
    reg = CSR_READ_4(sc, ALC_SRAM_RX_FIFO_LEN);
    reg &= SRAM_RX_FIFO_LEN_MASK;
    reg *= 8;
    if (reg > 8 * 1024)
        reg -= RX_FIFO_PAUSE_816X_RSVD;
    else
        reg -= RX_BUF_SIZE_MAX;
    reg /= 8;
    CSR_WRITE_4(sc, ALC_RX_FIFO_PAUSE_THRESH, ((reg << RX_FIFO_PAUSE_THRESH_LO_SHIFT) & RX_FIFO_PAUSE_THRESH_LO_MASK) |
        (((RX_FIFO_PAUSE_816X_RSVD / 8) << RX_FIFO_PAUSE_THRESH_HI_SHIFT) & RX_FIFO_PAUSE_THRESH_HI_MASK));

    /* Configure RxQ. */
    reg = (RXQ_CFG_RD_BURST_DEFAULT << RXQ_CFG_RD_BURST_SHIFT) & RXQ_CFG_RD_BURST_MASK;
    reg |= RXQ_CFG_RSS_MODE_DIS;
    reg |= (RXQ_CFG_816X_IDT_TBL_SIZE_DEFAULT << RXQ_CFG_816X_IDT_TBL_SIZE_SHIFT) & RXQ_CFG_816X_IDT_TBL_SIZE_MASK;
    if ((sc->alc_flags & ALC_FLAG_FASTETHER) == 0)
        reg |= RXQ_CFG_ASPM_THROUGHPUT_LIMIT_100M;
    CSR_WRITE_4(sc, ALC_RXQ_CFG, reg);

    /* Configure DMA parameters. */
    reg = DMA_CFG_OUT_ORDER | DMA_CFG_RD_REQ_PRI;
    reg |= sc->alc_rcb;
    if ((sc->alc_flags & ALC_FLAG_CMB_BUG) == 0)
        reg |= DMA_CFG_CMB_ENB;
    if ((sc->alc_flags & ALC_FLAG_SMB_BUG) == 0)
        reg |= DMA_CFG_SMB_ENB;
    else
        reg |= DMA_CFG_SMB_DIS;
    reg |= (sc->alc_dma_rd_burst & DMA_CFG_RD_BURST_MASK) << DMA_CFG_RD_BURST_SHIFT;
    reg |= (sc->alc_dma_wr_burst & DMA_CFG_WR_BURST_MASK) << DMA_CFG_WR_BURST_SHIFT;
    reg |= (DMA_CFG_RD_DELAY_CNT_DEFAULT << DMA_CFG_RD_DELAY_CNT_SHIFT) & DMA_CFG_RD_DELAY_CNT_MASK;
    reg |= (DMA_CFG_WR_DELAY_CNT_DEFAULT << DMA_CFG_WR_DELAY_CNT_SHIFT) & DMA_CFG_WR_DELAY_CNT_MASK;
    switch (AR816X_REV(sc->alc_rev)) {
    case AR816X_REV_A0:
    case AR816X_REV_A1:
        reg |= DMA_CFG_RD_CHNL_SEL_2;
        break;
    case AR816X_REV_B0:
        /* FALLTHROUGH */
    default:
        reg |= DMA_CFG_RD_CHNL_SEL_4;
        break;
    }
    CSR_WRITE_4(sc, ALC_DMA_CFG, reg);

    /*
     * Configure Tx/Rx MACs.
     *  - Auto-padding for short frames.
     *  - Enable CRC generation.
     *  Actual reconfiguration of MAC for resolved speed/duplex
     *  is followed after detection of link establishment.
     */
    reg = MAC_CFG_TX_CRC_ENB | MAC_CFG_TX_AUTO_PAD | MAC_CFG_FULL_DUPLEX |
        ((MAC_CFG_PREAMBLE_DEFAULT << MAC_CFG_PREAMBLE_SHIFT) & MAC_CFG_PREAMBLE_MASK);
    reg |= MAC_CFG_HASH_ALG_CRC32 | MAC_CFG_SPEED_MODE_SW;
    if ((sc->alc_flags & ALC_FLAG_FASTETHER) != 0)
        reg |= MAC_CFG_SPEED_10_100;
    else
        reg |= MAC_CFG_SPEED_1000;
    CSR_WRITE_4(sc, ALC_MAC_CFG, reg);

    /* Set up the receive filter. */
    alc_rxfilter(sc, promisc, allMulti, mchash);
    alc_rxvlan(sc);

    /* Acknowledge all pending interrupts and clear it. */
    CSR_WRITE_4(sc, ALC_INTR_MASK, ALC_INTRS);
    CSR_WRITE_4(sc, ALC_INTR_STATUS, 0xFFFFFFFF);
    CSR_WRITE_4(sc, ALC_INTR_STATUS, 0);

    sc->alc_running = true;
    idleIntrs = 0;
    rxWatch = AnaRxWatch();
    dryAt = -1;

    sc->alc_flags &= ~ALC_FLAG_LINK;
    /* Switch to the current media. */
    alc_mediachange();
    if (sc->alc_waitfails < ALC_DEAD_WAITS && anaInTime(&sc->alc_card)) return true;
    alc_stop();
    return false;
}

/* The running chip stands still or wrote nonsense: set it up again, at once the first time. If that did not help for a
 * minute it stays off, and recover() tries again after pauses of a few seconds. */
void AnathemaALC::fault(const char *why) {
    if (!sc->alc_card.pause) LOG("%s: chip reset", why);
    bool now = anaTrouble(&sc->alc_card);
    alc_begin(sc, 200);
    alc_stop();
    if (now) alc_init_locked();     /* if it fails, recover() tries again */
    if (!sc->alc_running) reportLink();
    txDone();
}

/* once a second while the interface is up: is the card still there, and if it is off, does it come back? */
void AnathemaALC::recover() {
    bool takes = true;

    if (sc->alc_running) {
        if (alc_begin(sc, 200)) {
            anaFine(&sc->alc_card);
            if (!sc->alc_card.pause) {
                sc->alc_waitsaid = false;
                if (lost) LOG("the card works again");
                lost = false;
            }
            return;
        }
        cold = true;                /* it may have been without power */
        alc_stop();
        reportLink();
    } else if (!anaAgain(&sc->alc_card)) {
        return;
    } else if (!(takes = takesWrites())) {      /* asked with four accesses, so it may be asked every few seconds */
    } else if (alc_init_locked()) {
        txDone();
        return;
    }
    if (takes) anaFailed(&sc->alc_card);
    else anaTrouble(&sc->alc_card);
    if (!lost) LOG("the card %s, trying again now and then", anaAnswers(&sc->alc_card) ? "cannot be set up" : "no longer answers");
    lost = true;
    txDone();
}

/* alc_stop */
void AnathemaALC::alc_stop() {
    uint32_t reg;

    /* Mark the interface down and cancel the watchdog timer. */
    sc->alc_running = false;
    sc->alc_flags &= ~ALC_FLAG_LINK;
    alc_update_stats();
    /* Disable interrupts. */
    CSR_WRITE_4(sc, ALC_INTR_MASK, 0);
    CSR_WRITE_4(sc, ALC_INTR_STATUS, 0xFFFFFFFF);
    /* Disable DMA. */
    reg = CSR_READ_4(sc, ALC_DMA_CFG);
    reg &= ~(DMA_CFG_CMB_ENB | DMA_CFG_SMB_ENB);
    reg |= DMA_CFG_SMB_DIS;
    CSR_WRITE_4(sc, ALC_DMA_CFG, reg);
    DELAY(1000);
    /* Stop Rx/Tx MACs. */
    alc_stop_mac(sc);
    /* Disable interrupts which might be touched in taskq handler. */
    CSR_WRITE_4(sc, ALC_INTR_STATUS, 0xFFFFFFFF);
    /* Disable L0s/L1s */
    alc_aspm_816x(sc, 0);
    sc->alc_tx_cnt = 0;
    /* The next start resets the chip before it may transfer again. */
    anaPCIQuiet(pci);
}

/* alc_mediachange_locked: PHY_RESET then mii_mediachg, i.e. atphy_reset and atphy_service(MII_MEDIACHG) */
void AnathemaALC::alc_mediachange() {
    sc->mii_ticks = 0;
    atphy_reset(sc);
    if (sc->mii_media == kMediaAuto || sc->mii_media == kMedia1000) {
        atphy_setmedia(sc);
    } else {
        /* a fixed 10/100 choice: atphy_service's forced-media path */
        uint16_t bmcr = sc->mii_media == kMedia100 ? BMCR_S100 : BMCR_S10;
        uint16_t anar = sc->mii_media == kMedia100 ? (sc->mii_fdx_fixed ? ANAR_TX_FD : ANAR_TX) :
                                                     (sc->mii_fdx_fixed ? ANAR_10_FD : ANAR_10);
        if (sc->mii_fdx_fixed) {
            bmcr |= BMCR_FDX;
            anar |= ANAR_PAUSE_TOWARDS;
        }
        if ((sc->alc_flags & ALC_FLAG_FASTETHER) == 0)
            PHY_WRITE(sc, MII_100T2CR, 0);
        PHY_WRITE(sc, MII_ANAR, anar | ANAR_CSMA);
        PHY_WRITE(sc, MII_BMCR, bmcr | BMCR_RESET | BMCR_AUTOEN | BMCR_STARTNEG);
    }
    /* the PHY was just reset: the link is down until the next tick sees it come back (mii_phy_update) */
    sc->media_active = false;
    sc->media_subtype = kMediaNone;
    sc->media_fdx = false;
    if (sc->alc_flags & ALC_FLAG_LINK) {
        alc_miibus_statchg(sc);
        reportLink();
    }
    linkReported = false;
}

/* mii_tick: atphy_service(MII_TICK), atphy_status, then alc_miibus_statchg when the media changed (mii_phy_update) */
void AnathemaALC::alc_mii_tick() {
    bool wasActive = sc->media_active;
    Media wasSubtype = sc->media_subtype;
    bool wasFdx = sc->media_fdx;

    if (sc->mii_media == kMediaAuto) {
        /* Read the status register twice; BMSR_LINK is latch-low. */
        uint32_t bmsr = PHY_READ(sc, MII_BMSR) | PHY_READ(sc, MII_BMSR);
        if (bmsr & BMSR_LINK) {
            sc->mii_ticks = 0;
        } else if (sc->mii_ticks++ != 0 &&
                   sc->mii_ticks > ((sc->alc_flags & ALC_FLAG_FASTETHER) ? MII_ANEGTICKS : MII_ANEGTICKS_GIGE)) {
            /* autonegotiation did not finish in time: start it again */
            sc->mii_ticks = 0;
            atphy_setmedia(sc);
        }
    }
    atphy_status(sc);
    if (sc->media_active != wasActive || sc->media_subtype != wasSubtype || sc->media_fdx != wasFdx) {
        alc_miibus_statchg(sc);
        reportLink();
    }
}

void AnathemaALC::reportLink() {
    bool up = (sc->alc_flags & ALC_FLAG_LINK) != 0;
    if (!up) {
        if (linkReported) LOG("link down");
        linkReported = false;
        setLinkStatus(kIONetworkLinkValid);
        return;
    }
    uint32_t speed = sc->media_subtype == kMedia1000 ? 1000 : sc->media_subtype == kMedia100 ? 100 : 10;
    const IONetworkMedium *m = speed == 1000 ? medium1000 :
        speed == 100 ? (sc->media_fdx ? medium100f : medium100h) : (sc->media_fdx ? medium10f : medium10h);
    setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, m, (uint64_t)speed * 1000000);
    LOG("link up, %u Mbit/s %s duplex%s", speed, sc->media_fdx ? "full" : "half",
        sc->media_txpause || sc->media_rxpause ? ", flow control" : "");
    linkReported = true;
    if (queue) queue->service(IOBasicOutputQueue::kServiceAsync);
}

/* ---- data path */

/* alc_txeof, with the consumer index from the mailbox (ALC_FLAG_CMB_BUG) */
int AnathemaALC::alc_txeof() {
    uint32_t cons, prod;
    int done = 0;

    if (sc->alc_tx_cnt == 0)
        return 0;
    prod = CSR_READ_2(sc, ALC_MBOX_TD_PRI0_CONS_IDX);
    if (prod >= ALC_TX_RING_CNT)    /* no place of the ring: not an answer */
        return 0;
    cons = sc->alc_tx_cons;
    for (; cons != prod; ALC_DESC_INC(cons, ALC_TX_RING_CNT)) {
        if (sc->alc_tx_cnt <= 0)
            break;
        sc->alc_tx_cnt--;
        done++;
    }
    sc->alc_tx_cons = cons;
    return done;
}

/* alc_encap and alc_start_tx for one frame, copied into the slot's buffer: one descriptor, EOP set */
UInt32 AnathemaALC::outputPacket(mbuf_t m, void *) {
    size_t len = mbuf_pkthdr_len(m);
    if (!sc->alc_running || !(sc->alc_flags & ALC_FLAG_LINK) || len > kMaxFrame || len < ETHER_HDR_LEN) {
        freePacket(m);
        if (stats) stats->outputErrors++;
        return kIOReturnOutputDropped;
    }
    /* Check descriptor overrun. */
    if (sc->alc_tx_cnt + 1 >= ALC_TX_RING_CNT - 3) {
        alc_txeof();
        if (sc->alc_tx_cnt + 1 >= ALC_TX_RING_CNT - 3) return kIOReturnOutputStall;
    }
    int prod = sc->alc_tx_prod;
    uint8_t *frame = txBuf.va + (size_t)prod * kBufSize;
    if (mbuf_copydata(m, 0, len, frame) != 0) {
        freePacket(m);
        if (stats) stats->outputErrors++;
        return kIOReturnOutputDropped;
    }
    UInt32 demand = 0;
    getChecksumDemand(m, kChecksumFamilyTCPIP, &demand);
    freePacket(m);

    uint32_t cflags = TD_ETHERNET;
    if (demand & (kChecksumIP | kChecksumTCP | kChecksumUDP)) {
        /*
         * AR81[3567]x requires offset of TCP/UDP header in its
         * Tx descriptor to perform Tx checksum offloading.
         */
        uint32_t ip_off = ETHER_HDR_LEN;
        if (((uint32_t)frame[12] << 8 | frame[13]) == ETHERTYPE_VLAN) ip_off += 4;
        if (len >= ip_off + 20) {
            uint32_t poff = ip_off + ((frame[ip_off] & 0x0f) << 2);
            if (demand & kChecksumIP) cflags |= TD_IPCSUM;
            if (demand & kChecksumTCP) cflags |= TD_TCPCSUM;
            if (demand & kChecksumUDP) cflags |= TD_UDPCSUM;
            /* Set TCP/UDP header offset. */
            cflags |= (poff << TD_L4HDR_OFFSET_SHIFT) & TD_L4HDR_OFFSET_MASK;
        }
    }
    struct tx_desc *desc = &sc->alc_tx_ring[prod];
    desc->len = htole32(TX_BYTES(len));
    desc->addr = htole64(txBuf.pa + (uint64_t)prod * kBufSize);
    desc->flags = htole32(cflags | TD_EOP);
    sc->alc_tx_cnt++;
    ALC_DESC_INC(prod, ALC_TX_RING_CNT);
    sc->alc_tx_prod = prod;

    __sync_synchronize();
    /* Kick. Assume we're using normal Tx priority queue. */
    CSR_WRITE_2(sc, ALC_MBOX_TD_PRI0_PROD_IDX, (uint16_t)sc->alc_tx_prod);
    if (stats) stats->outputPackets++;
    return kIOReturnOutputSuccess;
}

/* alc_rxeof: one frame from its nsegs RFD buffers into an mbuf */
void AnathemaALC::alc_rxeof(struct rx_rdesc *rrd, uint32_t *queued, uint32_t *bytes, uint32_t *errs) {
    uint32_t rdinfo, status;
    int nsegs, rx_cons;

    status = le32toh(rrd->status);
    rdinfo = le32toh(rrd->rdinfo);
    rx_cons = RRD_RD_IDX(rdinfo);
    nsegs = RRD_RD_CNT(rdinfo);

    uint32_t rxlen = RRD_BYTES(status);
    if ((status & (RRD_ERR_SUM | RRD_ERR_LENGTH)) != 0) {
        /*
         * We want to pass the following frames to upper
         * layer regardless of error status of Rx return
         * ring.
         *
         *  o IP/TCP/UDP checksum is bad.
         *  o frame length and protocol specific length
         *     does not match.
         */
        if ((status & (RRD_ERR_CRC | RRD_ERR_ALIGN | RRD_ERR_TRUNC | RRD_ERR_RUNT)) != 0) {
            (*errs)++;
            return;
        }
    }
    /* It seems that L1C/L2C controller has no way to tell hardware to strip CRC bytes. */
    if (rxlen < ETHER_HDR_LEN + ETHER_CRC_LEN || rxlen > (uint32_t)nsegs * sc->alc_buf_size ||
        rxlen - ETHER_CRC_LEN > kMaxRxFrame || rx_cons >= ALC_RX_RING_CNT) {
        (*errs)++;
        return;
    }
    uint32_t len = rxlen - ETHER_CRC_LEN;
    mbuf_t m = allocatePacket(len);
    if (!m) {
        (*errs)++;
        return;
    }
    uint32_t off = 0;
    for (int count = 0; count < nsegs && off < len; count++, ALC_DESC_INC(rx_cons, ALC_RX_RING_CNT)) {
        uint32_t chunk = len - off < (uint32_t)sc->alc_buf_size ? len - off : (uint32_t)sc->alc_buf_size;
        if (mbuf_copyback(m, off, chunk, rxBuf.va + (size_t)rx_cons * kBufSize, MBUF_DONTWAIT) != 0) {
            freePacket(m);
            (*errs)++;
            return;
        }
        off += chunk;
    }
    /* Due to hardware bugs, Rx checksum offloading was intentionally disabled. */
    netif->inputPacket(m, len, IONetworkInterface::kInputOptionQueuePacket);
    (*queued)++;
    *bytes += len;
}

/* alc_rxintr */
int AnathemaALC::alc_rxintr(int count, int *served) {
    struct rx_rdesc *rrd;
    uint32_t nsegs, status, len, queued = 0, bytes = 0, errs = 0;
    int rr_cons, prog;
    bool eio = false;

    rr_cons = sc->alc_rr_cons;
    for (prog = 0; sc->alc_running;) {
        if (count-- <= 0)
            break;
        rrd = &sc->alc_rr_ring[rr_cons];
        status = le32toh(rrd->status);
        if ((status & RRD_VALID) == 0)
            break;
        __sync_synchronize();
        nsegs = RRD_RD_CNT(le32toh(rrd->rdinfo));
        len = RRD_BYTES(status);
        /* This should not happen! Counted on, the producer index would no longer be the card's. */
        if (nsegs == 0 || ((status & (RRD_ERR_SUM | RRD_ERR_LENGTH)) == 0 && nsegs != (len + sc->alc_buf_size - 1) / sc->alc_buf_size)) {
            eio = true;
            break;
        }
        alc_rxeof(rrd, &queued, &bytes, &errs);
        /* Clear Rx return status. */
        rrd->status = 0;
        ALC_DESC_INC(rr_cons, ALC_RR_RING_CNT);
        sc->alc_rx_cons += nsegs;
        sc->alc_rx_cons %= ALC_RR_RING_CNT;
        prog += nsegs;
    }

    if (prog > 0) {
        /* Update the consumer index. */
        sc->alc_rr_cons = rr_cons;
        __sync_synchronize();
        /* Let controller know availability of new Rx buffers. */
        CSR_WRITE_2(sc, ALC_MBOX_RD0_PROD_IDX, (uint16_t)sc->alc_rx_cons);
    }
    if (queued) netif->flushInputQueue();
    if (stats) { stats->inputPackets += queued; stats->inputErrors += errs; }
    /* IONetworkingFamily on 27 leaves the BSD input counters at 0, so count received frames there ourselves */
    if (queued || errs) ifnet_stat_increment_in(netif->getIfnet(), queued, bytes, errs);

    *served += prog;
    return (eio ? EIO : count > 0 ? 0 : EAGAIN);
}

/* alc_watchdog, counted from the last frame sent: a timer set anew by every frame queued never ends */
void AnathemaALC::alc_watchdog() {
    if (!txWatch.stalled(sc->alc_tx_cnt > 0, sc->alc_tx_cons, (sc->alc_flags & ALC_FLAG_LINK) == 0))
        return;
    if (stats) stats->outputErrors++;
    fault("watchdog timeout");
}

/* alc_stats_update, folded into IONetworkStats (output packets are counted in outputPacket, input in alc_rxintr) */
void AnathemaALC::alc_update_stats() {
    struct smb sb;
    if (!sc->alc_res || sc->alc_card.gone) return;
    alc_stats_update(sc, &sb);
    if (!stats) return;
    stats->collisions += sb.tx_single_colls + sb.tx_multi_colls * 2 + sb.tx_late_colls +
                         sb.tx_excess_colls * HDPX_CFG_RETRY_DEFAULT;
    stats->outputErrors += sb.tx_late_colls + sb.tx_excess_colls + sb.tx_underrun + sb.tx_pkts_truncated;
    stats->inputErrors += sb.rx_crcerrs + sb.rx_lenerrs + sb.rx_runts + sb.rx_pkts_truncated + sb.rx_fifo_oflows +
                          sb.rx_rrs_errs + sb.rx_alignerrs;
}

/* alc_intr: ours if a cause we use is set; disable interrupts and let the work loop run alc_int_task */
bool AnathemaALC::interruptFilter(IOFilterInterruptEventSource *) {
    uint32_t status = CSR_READ_4(sc, ALC_INTR_STATUS);
    if (status == 0xFFFFFFFF || (status & ALC_INTRS) == 0)
        return false;
    /* Disable interrupts. */
    CSR_WRITE_4(sc, ALC_INTR_STATUS, INTR_DIS_INT);
    return true;
}

/* alc_int_task */
void AnathemaALC::interrupt(IOInterruptEventSource *src, int) {
    uint32_t status;
    int more = 0, served = 0;

    if (!sc->alc_running || !alc_begin(sc, 200)) return;    /* gone: the next tick sees it too */

    for (int pass = 0; pass < 8; pass++) {
        status = CSR_READ_4(sc, ALC_INTR_STATUS);
        if (sc->alc_morework != 0) {
            sc->alc_morework = 0;
            status |= INTR_RX_PKT;
        }
        if ((status & ALC_INTRS) == 0)
            break;

        /* Acknowledge interrupts but still disable interrupts. */
        CSR_WRITE_4(sc, ALC_INTR_STATUS, status | INTR_DIS_INT);

        more = 0;
        if (sc->alc_running) {
            if ((status & INTR_RX_PKT) != 0) {
                more = alc_rxintr(sc->alc_process_limit, &served);
                if (more == EAGAIN)
                    sc->alc_morework = 1;
                else if (more == EIO) {
                    fault("a received frame with an impossible number of pieces");
                    return;
                }
            }
            if ((status & (INTR_DMA_RD_TO_RST | INTR_DMA_WR_TO_RST | INTR_TXQ_TO_RST)) != 0) {
                fault((status & INTR_DMA_RD_TO_RST) != 0 ? "DMA read error" :
                    (status & INTR_DMA_WR_TO_RST) != 0 ? "DMA write error" : "transmit queue error");
                return;
            }
            served += alc_txeof();
            txDone();
        }
        if (more != EAGAIN && (CSR_READ_4(sc, ALC_INTR_STATUS) & ALC_INTRS) == 0)
            break;
    }

    /* A cause that never goes away calls us again at once, for ever, and a processor has nothing else to do. */
    if (served) idleIntrs = 0;
    else if (src && ++idleIntrs >= ALC_IDLE_INTRS) {
        idleIntrs = 0;
        fault("interrupts without end");
        return;
    }
    if (sc->alc_running) {
        /* Re-enable interrupts; causes still pending (not acknowledged above) raise a new one. */
        CSR_WRITE_4(sc, ALC_INTR_STATUS, 0);
    }
}

/* alc_tick */
void AnathemaALC::tick(IOTimerEventSource *src) {
    if (!enabled) return;
    second();
    src->setTimeoutMS(1000);
}

void AnathemaALC::second() {
    if (anaPCIBack(&back, pci, kIOPCIConfigBaseAddress0, sc->alc_running)) {
        LOG("the card lost its power, its settings are back");
        cold = true;
    }
    recover();
    if (!sc->alc_running) return;
    alc_mii_tick();
    if (sc->alc_waitfails >= ALC_DEAD_WAITS) { fault("the PHY does not answer"); return; }
    alc_update_stats();
    /*
     * alc(4) does not rely on Tx completion interrupts to reclaim
     * transferred buffers. Instead Tx completion interrupts are
     * used to hint for scheduling Tx task. So it's necessary to
     * release transmitted buffers by kicking Tx completion
     * handler. This limits the maximum reclamation delay to a hz.
     */
    interrupt(NULL, 0);   /* anything a lost MSI left behind: without it, one lost and nothing is received any more */
    if (!sc->alc_running) return;
    alc_txeof();
    alc_watchdog();
    if (!sc->alc_running) return;
    if (int look = anaRxLook(&rxWatch, (uint32_t)sc->alc_rr_cons, ALC_RR_RING_CNT,
            [this](uint32_t i) { return !(le32toh(((volatile struct rx_rdesc *)sc->alc_rr_ring)[i].status) & RRD_VALID); })) {
        if (look == kRxServe) { sc->alc_morework = 1; interrupt(NULL, 0); }
        else fault("receiving stands still");
        if (!sc->alc_running) return;
    }
    /* All reports lost: our ring looks idle for ever, but the card has taken every buffer it was given and waits for more.
     * Only "every": a chip may count buffers it has merely fetched ahead. */
    int at = CSR_READ_2(sc, ALC_MBOX_RD01_CONS_IDX) == sc->alc_rx_cons ? sc->alc_rr_cons : -1;
    __sync_synchronize();
    if (at >= 0 && (le32toh(((volatile struct rx_rdesc *)sc->alc_rr_ring)[at].status) & RRD_VALID) != 0) at = -1;
    bool dry = at >= 0 && at == dryAt;
    dryAt = dry ? -1 : at;
    if (dry) { fault("receive reports got lost"); return; }
    txDone();
}

/* ---- IOKit glue */

bool AnathemaALC::createWorkLoop() {
    if (!workLoop) workLoop = IOWorkLoop::workLoop();
    return workLoop != NULL;
}

IOWorkLoop *AnathemaALC::getWorkLoop() const { return workLoop; }

IOOutputQueue *AnathemaALC::createOutputQueue() { return IOGatedOutputQueue::withTarget(this, getWorkLoop(), 1024); }

/*
 * alc_attach's interrupt choice: MSI-X, then MSI, then the legacy line, with MSI-X off by default on the Killer
 * parts ("reported by several users to not work well"). One message either way (ALC_MSI_MESSAGES).
 */
bool AnathemaALC::setupInterrupt(IOService *provider) {
    int index = 0, type = 0, chosen = 0;
    bool msixDisable = (sc->alc_flags & ALC_FLAG_E2X00) != 0;

    sc->alc_flags &= ~(ALC_FLAG_MSI | ALC_FLAG_MSIX);
    intrName = "legacy interrupt";
    if (!msixDisable && pci->configureInterrupts(kIOInterruptTypePCIMessagedX, 1, 1) == kIOReturnSuccess) {
        for (index = 0; pci->getInterruptType(index, &type) == kIOReturnSuccess; index++)
            if (type & kIOInterruptTypePCIMessagedX) { chosen = index; sc->alc_flags |= ALC_FLAG_MSIX; break; }
    }
    if (!(sc->alc_flags & ALC_FLAG_MSIX) &&
        pci->configureInterrupts(kIOInterruptTypePCIMessaged, 1, 1) == kIOReturnSuccess) {
        for (index = 0; pci->getInterruptType(index, &type) == kIOReturnSuccess; index++)
            if ((type & kIOInterruptTypePCIMessaged) && !(type & kIOInterruptTypePCIMessagedX)) {
                chosen = index; sc->alc_flags |= ALC_FLAG_MSI; break;
            }
    }
    if (sc->alc_flags & ALC_FLAG_MSIX) intrName = "MSI-X";
    else if (sc->alc_flags & ALC_FLAG_MSI) intrName = "MSI";
    /*
     * AR816x controller has a silicon bug that MSI interrupt
     * does not assert if PCIM_CMD_INTxDIS bit of command
     * register is set.
     */
    if (sc->alc_flags & ALC_FLAG_MSI) {
        uint16_t cmd = pci->configRead16(kIOPCIConfigCommand);
        if (cmd & kIOPCICommandInterruptDisable)
            pci->configWrite16(kIOPCIConfigCommand, cmd & ~kIOPCICommandInterruptDisable);
    }
    irq = IOFilterInterruptEventSource::filterInterruptEventSource(this,
        OSMemberFunctionCast(IOInterruptEventAction, this, &AnathemaALC::interrupt),
        OSMemberFunctionCast(IOFilterInterruptAction, this, &AnathemaALC::interruptFilter),
        provider, chosen);
    if (!irq || workLoop->addEventSource(irq) != kIOReturnSuccess) return false;
    irq->enable();
    anaPCIQuiet(pci);   /* macOS switched it on for the interrupt; ours comes with our rings */
    return true;
}

/* alc_attach */
bool AnathemaALC::start(IOService *provider) {
    uint16_t dev, burst;
    UInt8 base = 0;

    if (anxOff("alc")) return false;
    pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci) return false;
    pci->retain();   /* released in free() */
    sc = &sc_;
    bzero(sc, sizeof(*sc));
    if (pci->configRead16(kIOPCIConfigVendorID) != VENDORID_ATHEROS_L1) return false;
    dev = pci->configRead16(kIOPCIConfigDeviceID);
    for (const struct alc_ident &id : alc_ident_table)
        if (id.deviceid == dev) { sc->alc_ident = &id; break; }
    if (!sc->alc_ident) return false;
    if (!super::start(provider)) return false;   /* creates the work loop and output queue */
    if (!pci->open(this)) { LOG("cannot open the PCI device"); goto fail; }

    if (pci->hasPCIPowerManagement(kPCIPMCD3Support)) pci->enablePCIPowerManagement(kPCIPMCSPowerStateD0);
    anaPCIQuiet(pci);   /* on again once the chip is reset and has our ring addresses */
    anaKeepBack(pci);
    pci->setMemoryEnable(true);
    map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
    if (!map) { LOG("cannot map BAR0"); goto fail; }
    sc->alc_res = (volatile uint8_t *)map->getVirtualAddress();
    sc->alc_rev = pci->configRead8(kIOPCIConfigRevisionID);
    sc->alc_card.alive = (volatile uint32_t *)(sc->alc_res + ALC_MASTER_CFG);
    if (!alc_begin(sc, 2000)) { LOG("the card does not answer"); goto fail; }

    /* Set PHY address. */
    sc->alc_phyaddr = ALC_PHY_ADDR;

    switch (dev) {
    case DEVICEID_ATHEROS_E2200:
    case DEVICEID_ATHEROS_E2400:
    case DEVICEID_ATHEROS_E2500:
        sc->alc_flags |= ALC_FLAG_E2X00;
        /* FALLTHROUGH */
    case DEVICEID_ATHEROS_AR8161:
        if (pci->configRead16(kIOPCIConfigSubSystemVendorID) == VENDORID_ATHEROS_L1 &&
            pci->configRead16(kIOPCIConfigSubSystemID) == 0x0091 && sc->alc_rev == 0)
            sc->alc_flags |= ALC_FLAG_LINK_WAR;
        /* FALLTHROUGH */
    case DEVICEID_ATHEROS_AR8171:
        sc->alc_flags |= ALC_FLAG_AR816X_FAMILY;
        break;
    case DEVICEID_ATHEROS_AR8162:
    case DEVICEID_ATHEROS_AR8172:
        sc->alc_flags |= ALC_FLAG_FASTETHER | ALC_FLAG_AR816X_FAMILY;
        break;
    }
    sc->alc_flags |= ALC_FLAG_JUMBO;
    /*
     * It seems that AR813x/AR815x has silicon bug for SMB. In
     * addition, Atheros said that enabling SMB wouldn't improve
     * performance. However I think it's bad to access lots of
     * registers to extract MAC statistics.
     */
    sc->alc_flags |= ALC_FLAG_SMB_BUG;
    /* Don't use Tx CMB. It is known to have silicon bug. */
    sc->alc_flags |= ALC_FLAG_CMB_BUG;
    sc->alc_chip_rev = CSR_READ_4(sc, ALC_MASTER_CFG) >> MASTER_CHIP_REV_SHIFT;
    LOG("%s: PCI revision 0x%02x (AR816x rev %d), chip id/revision 0x%04x, %u Tx FIFO, %u Rx FIFO",
        sc->alc_ident->name, sc->alc_rev, AR816X_REV(sc->alc_rev), sc->alc_chip_rev,
        CSR_READ_4(sc, ALC_SRAM_TX_FIFO_LEN) * 8, CSR_READ_4(sc, ALC_SRAM_RX_FIFO_LEN) * 8);

    /* Initialize DMA parameters. */
    sc->alc_dma_rd_burst = 0;
    sc->alc_dma_wr_burst = 0;
    sc->alc_rcb = DMA_CFG_RCB_64;
    if (pci->findPCICapability(kIOPCICapabilityIDPCIExpress, &base) != 0 && base != 0) {
        sc->alc_flags |= ALC_FLAG_PCIE;
        sc->alc_expcap = base;
        burst = CSR_READ_2(sc, base + PCIER_DEVICE_CTL);
        sc->alc_dma_rd_burst = (burst & PCIEM_CTL_MAX_READ_REQUEST) >> 12;
        sc->alc_dma_wr_burst = (burst & PCIEM_CTL_MAX_PAYLOAD) >> 5;
        if (alc_dma_burst[sc->alc_dma_rd_burst] > 1024)
            sc->alc_dma_rd_burst = 3;
        if (alc_dma_burst[sc->alc_dma_wr_burst] > 1024)
            sc->alc_dma_wr_burst = 3;
        /*
         * Force maximum payload size to 128 bytes for
         * E2200/E2400/E2500/AR8162/AR8171/AR8172.
         * Otherwise it triggers DMA write error.
         */
        sc->alc_dma_wr_burst = 0;
        alc_init_pcie(sc);
    }

    /* Reset PHY. */
    alc_phy_reset_816x(sc);

    /* Reset the ethernet controller. */
    alc_stop_mac(sc);
    alc_reset(sc);
    if (sc->alc_waitfails >= ALC_DEAD_WAITS || !anaInTime(&sc->alc_card)) { LOG("the card cannot be set up"); goto fail; }

    sc->alc_int_rx_mod = ALC_IM_RX_TIMER_DEFAULT;
    sc->alc_int_tx_mod = ALC_IM_TX_TIMER_DEFAULT;
    sc->alc_process_limit = ALC_PROC_DEFAULT;
    sc->mii_media = kMediaAuto;

    /* alc_dma_alloc */
    if (!allocDma(txRing, ALC_TX_RING_SZ) || !allocDma(rxRing, ALC_RX_RING_SZ) || !allocDma(rrRing, ALC_RR_RING_SZ) ||
        !allocDma(cmbBlk, ALC_CMB_SZ) || !allocDma(smbBlk, ALC_SMB_SZ) ||
        !allocDma(txBuf, (size_t)ALC_TX_RING_CNT * kBufSize) || !allocDma(rxBuf, (size_t)ALC_RX_RING_CNT * kBufSize)) {
        LOG("cannot allocate DMA memory");
        goto fail;
    }
    sc->alc_tx_ring = (struct tx_desc *)txRing.va;
    sc->alc_tx_ring_paddr = txRing.pa;
    sc->alc_rx_ring = (struct rx_desc *)rxRing.va;
    sc->alc_rx_ring_paddr = rxRing.pa;
    sc->alc_rr_ring = (struct rx_rdesc *)rrRing.va;
    sc->alc_rr_ring_paddr = rrRing.pa;
    sc->alc_cmb_paddr = cmbBlk.pa;
    sc->alc_smb = (struct smb *)smbBlk.va;
    sc->alc_smb_paddr = smbBlk.pa;

    /* The reset leaves the last owner's ring addresses in: ours first, then the interrupt (shared/pci_quiet.h). */
    CSR_WRITE_4(sc, ALC_TX_BASE_ADDR_HI, ALC_ADDR_HI(sc->alc_tx_ring_paddr));
    CSR_WRITE_4(sc, ALC_TDL_HEAD_ADDR_LO, ALC_ADDR_LO(sc->alc_tx_ring_paddr));
    CSR_WRITE_4(sc, ALC_TDH_HEAD_ADDR_LO, 0);
    CSR_WRITE_4(sc, ALC_RX_BASE_ADDR_HI, ALC_ADDR_HI(sc->alc_rx_ring_paddr));
    CSR_WRITE_4(sc, ALC_RD0_HEAD_ADDR_LO, ALC_ADDR_LO(sc->alc_rx_ring_paddr));
    CSR_WRITE_4(sc, ALC_RRD0_HEAD_ADDR_LO, ALC_ADDR_LO(sc->alc_rr_ring_paddr));
    if (!setupInterrupt(provider)) { LOG("could not set up interrupt handler."); goto fail; }

    /* Load station address. */
    alc_get_macaddr_816x(sc);
    memcpy(macAddr.bytes, sc->alc_eaddr, ETHER_ADDR_LEN);
    if ((macAddr.bytes[0] & 1) || !(macAddr.bytes[0] | macAddr.bytes[1] | macAddr.bytes[2] | macAddr.bytes[3] |
                                    macAddr.bytes[4] | macAddr.bytes[5])) {
        LOG("no valid station address (%02x:%02x:%02x:%02x:%02x:%02x)", macAddr.bytes[0], macAddr.bytes[1],
            macAddr.bytes[2], macAddr.bytes[3], macAddr.bytes[4], macAddr.bytes[5]);
        goto fail;
    }

    alc_config_msi(sc);

    timer = IOTimerEventSource::timerEventSource(this,
        OSMemberFunctionCast(IOTimerEventSource::Action, this, &AnathemaALC::tick));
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
            if (e.slot == &medium1000 && (sc->alc_flags & ALC_FLAG_FASTETHER)) { *e.slot = NULL; continue; }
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
    LOG("%s (1969:%04x rev 0x%02x), MAC %02x:%02x:%02x:%02x:%02x:%02x, %s", sc->alc_ident->name, dev, sc->alc_rev,
        macAddr.bytes[0], macAddr.bytes[1], macAddr.bytes[2], macAddr.bytes[3], macAddr.bytes[4], macAddr.bytes[5],
        intrName);
    return true;

fail:
    stop(provider);
    return false;
}

/* alc_detach */
void AnathemaALC::stop(IOService *provider) {
    if (netif) {
        detachInterface(netif, true);
        netif->release();
        netif = NULL;
    }
    enabled = false;
    if (sc && sc->alc_card.alive) alc_begin(sc, 200);
    if (sc && sc->alc_card.alive && sc->alc_running) alc_stop();
    /* alc_setwol_816x without wake-on-LAN: the PHY is powered down when the driver goes away */
    if (sc && sc->alc_card.alive && !sc->alc_card.gone) alc_phy_down(sc);
    if (timer) { timer->cancelTimeout(); workLoop->removeEventSource(timer); timer->release(); timer = NULL; }
    if (irq) { irq->disable(); workLoop->removeEventSource(irq); irq->release(); irq = NULL; }
    anaPCIQuiet(pci);
    anaKeepAsk(&keep, pci, txRing.md != NULL, "AnathemaALC");
    if (pci) pci->close(this);
    super::stop(provider);
}

void AnathemaALC::free() {
    freeDma(txRing);
    freeDma(rxRing);
    freeDma(rrRing);
    freeDma(cmbBlk);
    freeDma(smbBlk);
    freeDma(txBuf);
    freeDma(rxBuf);
    OSSafeReleaseNULL(media);
    OSSafeReleaseNULL(map);
    OSSafeReleaseNULL(workLoop);
    OSSafeReleaseNULL(pci);
    super::free();
}

bool AnathemaALC::configureInterface(IONetworkInterface *interface) {
    if (!super::configureInterface(interface)) return false;
    IONetworkData *data = interface->getParameter(kIONetworkStatsKey);
    if (!data || !(stats = (IONetworkStats *)data->getBuffer())) return false;
    return true;
}

/* alc_init */
IOReturn AnathemaALC::enable(IONetworkInterface *) {
    if (enabled) return kIOReturnSuccess;
    enabled = true;
    lost = false;
    sc->alc_card.pause = sc->alc_card.next = 0;
    if (!alc_init_locked()) {       /* the interface is up all the same, and recover() keeps trying */
        anaFailed(&sc->alc_card);
        LOG("the card %s, trying again now and then", anaAnswers(&sc->alc_card) ? "cannot be set up" : "no longer answers");
        lost = true;
    }
    queue->setCapacity(1024);
    queue->start();
    timer->setTimeoutMS(1000);
    return kIOReturnSuccess;
}

IOReturn AnathemaALC::disable(IONetworkInterface *) {
    if (!enabled) return kIOReturnSuccess;
    enabled = false;
    queue->stop();
    queue->flush();
    queue->setCapacity(0);
    timer->cancelTimeout();
    alc_begin(sc, 200);
    alc_stop();
    linkReported = false;
    setLinkStatus(kIONetworkLinkValid);
    return kIOReturnSuccess;
}

/*
 * System sleep (S3) takes the chip's power. With power states registered the family calls disable() before that and
 * enable() after it, for an interface that is up, and enable() sets the rings and the chip up again.
 */
IOReturn AnathemaALC::registerWithPolicyMaker(IOService *policyMaker) {
    static IOPMPowerState states[2] = {
        {kIOPMPowerStateVersion1, 0, 0, 0},
        {kIOPMPowerStateVersion1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn},
    };
    return policyMaker->registerPowerDriver(this, states, 2);
}

IOReturn AnathemaALC::setPowerState(unsigned long state, IOService *) {
    if (state && pci && asleep) {
        pci->setMemoryEnable(true);
        cold = true;                 /* alc_resume: the PHY is reset by the next enable() */
        LOG("awake");
    } else if (!state && !asleep) {
        LOG("going to sleep%s", enabled ? " with the interface still enabled" : "");
    }
    asleep = state == 0;
    anaPCIBackForget(&back);     /* macOS keeps its own copy over the sleep, in the same place */
    return IOPMAckImplied;
}

/* no tag offload, but frames with a VLAN tag (4 bytes more) pass whole: without this macOS gives a VLAN on this card 1496 bytes */
UInt32 AnathemaALC::getFeatures() const {
    return kIONetworkFeatureSoftwareVlan;
}

IOReturn AnathemaALC::getHardwareAddress(IOEthernetAddress *addr) {
    *addr = macAddr;
    return kIOReturnSuccess;
}

IOReturn AnathemaALC::setHardwareAddress(const IOEthernetAddress *addr) {
    macAddr = *addr;
    if (sc->alc_running) writeStationAddress();
    return kIOReturnSuccess;
}

IOReturn AnathemaALC::setPromiscuousMode(bool active) {
    promisc = active;
    writeFilter();
    return kIOReturnSuccess;
}

IOReturn AnathemaALC::setMulticastMode(bool active) {
    if (!active) { mchash[0] = mchash[1] = 0; allMulti = false; writeFilter(); }
    return kIOReturnSuccess;
}

/* alc_hash_maddr */
IOReturn AnathemaALC::setMulticastList(IOEthernetAddress *addrs, UInt32 count) {
    mchash[0] = mchash[1] = 0;
    allMulti = count > kMaxMulticast;
    for (UInt32 i = 0; i < count && !allMulti; i++) {
        uint32_t crc = ether_crc32_be(addrs[i].bytes, ETHER_ADDR_LEN);
        mchash[crc >> 31] |= 1u << ((crc >> 26) & 0x1f);
    }
    writeFilter();
    return kIOReturnSuccess;
}

/* TX checksum offload as alc(4) enables it for the AR816x (ALC_CSUM_FEATURES); no RX checksum offload */
IOReturn AnathemaALC::getChecksumSupport(UInt32 *mask, UInt32 family, bool isOutput) {
    if (family != kChecksumFamilyTCPIP) return kIOReturnUnsupported;
    *mask = isOutput ? (kChecksumIP | kChecksumTCP | kChecksumUDP) : 0;
    return kIOReturnSuccess;
}

IOReturn AnathemaALC::selectMedium(const IONetworkMedium *medium) {
    if (!medium) medium = mediumAuto;
    if (medium == mediumAuto) {
        sc->mii_media = kMediaAuto;
        sc->mii_fdx_fixed = false;
    } else if (medium == medium1000) {
        sc->mii_media = kMedia1000;
        sc->mii_fdx_fixed = true;
    } else {
        sc->mii_media = (medium == medium100h || medium == medium100f) ? kMedia100 : kMedia10;
        sc->mii_fdx_fixed = medium == medium100f || medium == medium10f;
    }
    setSelectedMedium(medium);
    if (sc->alc_running && alc_begin(sc, 300)) alc_mediachange();
    return kIOReturnSuccess;
}

const OSString *AnathemaALC::newVendorString() const {
    return OSString::withCString((sc && (sc->alc_flags & ALC_FLAG_E2X00)) ? "Killer" : "Qualcomm Atheros");
}
const OSString *AnathemaALC::newModelString() const {
    return OSString::withCString(sc && sc->alc_ident ? sc->alc_ident->name : "Ethernet");
}
