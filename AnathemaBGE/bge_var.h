/* AnathemaBGE: the softc shared by the port of OpenBSD's bge(4) and brgphy(4) (bge.cpp, brgphy.cpp) and the IOKit
 * side (AnathemaBGE.cpp). Written for Anathema. The field names are bge(4)'s where the port uses them unchanged;
 * the ifnet, mii and mbuf parts of OpenBSD's struct bge_softc are replaced by plain fields and callbacks. */
#ifndef ANATHEMA_BGE_VAR_H
#define ANATHEMA_BGE_VAR_H

#include "bge_osdep.h"
#include "../shared/net_card.h"
#include "if_bgereg.h"
#include "bge_mii.h"
#include "brgphyreg.h"

/* every ring slot owns a fixed buffer that frames are copied through */
#define BGE_BUF_SIZE        2048
#define BGE_MAX_FRAME       (ETHER_MAX_LEN - ETHER_CRC_LEN)
#define BGE_MAX_MCAST       64

/* PHY media, the part of OpenBSD's ifmedia words the port needs */
enum bge_media { BGE_MEDIA_NONE = 0, BGE_MEDIA_10, BGE_MEDIA_100, BGE_MEDIA_1000, BGE_MEDIA_AUTO };
#define BGE_FLOW_TXPAUSE    0x1
#define BGE_FLOW_RXPAUSE    0x2

/* PHY service commands (OpenBSD mii(4)) */
#define MII_POLLSTAT        1
#define MII_MEDIACHG        2
#define MII_TICK            3

/* receive checksum results handed to the IOKit side */
#define BGE_RXCSUM_IP4      0x1     /* an IPv4 header was checked */
#define BGE_RXCSUM_IP4_OK   0x2
#define BGE_RXCSUM_L4_OK    0x4     /* the TCP/UDP checksum is good */
#define BGE_RXCSUM_TCP      0x8

/* bge(4)'s reset kinds (if_bge.c) */
#define BGE_RESET_SHUTDOWN  0
#define BGE_RESET_START     1
#define BGE_RESET_SUSPEND   2

/* if_bge.c 1.409: chip families (also in if_bgereg.h's softc, which this port leaves out) */
#define BGE_TXRING_VALID        0x00000001
#define BGE_RXRING_VALID        0x00000002
#define BGE_JUMBO_RXRING_VALID  0x00000004
#define BGE_RX_ALIGNBUG         0x00000008
#define BGE_PCIX                0x00000010
#define BGE_PCIE                0x00000020
#define BGE_ASF_MODE            0x00000040
#define BGE_NO_EEPROM           0x00000080
#define BGE_JUMBO_CAPABLE       0x00000100
#define BGE_FIBER_TBI           0x00000200
#define BGE_FIBER_MII           0x00000400
#define BGE_IS_5788             0x00000800
#define BGE_5705_PLUS           0x00001000
#define BGE_575X_PLUS           0x00002000
#define BGE_5755_PLUS           0x00004000
#define BGE_5714_FAMILY         0x00008000
#define BGE_5700_FAMILY         0x00010000
#define BGE_5717_PLUS           0x00020000
#define BGE_57765_PLUS          0x00040000
#define BGE_APE                 0x00080000
#define BGE_CPMU_PRESENT        0x00100000
#define BGE_TAGGED_STATUS       0x00200000
#define BGE_MSI                 0x00400000
#define BGE_RDMA_BUG            0x00800000
#define BGE_JUMBO_RING          0x01000000
#define BGE_JUMBO_STD           0x02000000
#define BGE_JUMBO_FRAME         0x04000000

#define BGE_PHY_NO_3LED         0x00000001
#define BGE_PHY_10_100_ONLY     0x00000002
#define BGE_PHY_CRC_BUG         0x00000004
#define BGE_PHY_ADC_BUG         0x00000008
#define BGE_PHY_5704_A0_BUG     0x00008010
#define BGE_PHY_JITTER_BUG      0x00000020
#define BGE_PHY_BER_BUG         0x00000040
#define BGE_PHY_ADJUST_TRIM     0x00000080
#define BGE_PHY_NO_WIRESPEED    0x00000100

#define BGE_MFW_ON_RXCPU        0x00000001
#define BGE_MFW_ON_APE          0x00000002

#define BGE_STS_LINK            0x00000001
#define BGE_STS_LINK_EVT        0x00000002
#define BGE_STS_AUTOPOLL        0x00000004
#define BGE_STS_BIT(sc, x)      ((sc)->bge_sts & (x))
#define BGE_STS_SETBIT(sc, x)   ((sc)->bge_sts |= (x))
#define BGE_STS_CLRBIT(sc, x)   ((sc)->bge_sts &= ~(x))

#define BGE_TIMEOUT             100000
/* every wait of the port, bounded by bge_begin(): over at once when the card is gone or the time is up */
#define DELAY(us)               anaWait(&sc->sc_card, (us))
#define delay(us)               anaWait(&sc->sc_card, (us))
#define BGE_DEAD_WAITS          16
#define BGE_WAITS(sc)           anaInTime(&(sc)->sc_card)
/* what went wrong in a set-up, only the first time: a dead card is tried again and again */
#define BGE_SAY(sc, fmt, ...)   do { if (!(sc)->sc_card.pause) printf("%s: " fmt "\n", (sc)->bge_dev.dv_xname, ##__VA_ARGS__); } while (0)
#define BGE_TXCONS_UNSET        0xFFFF

#define BGE_IS_JUMBO_CAPABLE(sc)    ((sc)->bge_flags & BGE_JUMBO_CAPABLE)
#define BGE_IS_5700_FAMILY(sc)      ((sc)->bge_flags & BGE_5700_FAMILY)
#define BGE_IS_5705_PLUS(sc)        ((sc)->bge_flags & BGE_5705_PLUS)
#define BGE_IS_5714_FAMILY(sc)      ((sc)->bge_flags & BGE_5714_FAMILY)
#define BGE_IS_575X_PLUS(sc)        ((sc)->bge_flags & BGE_575X_PLUS)
#define BGE_IS_5755_PLUS(sc)        ((sc)->bge_flags & BGE_5755_PLUS)
#define BGE_IS_5717_PLUS(sc)        ((sc)->bge_flags & BGE_5717_PLUS)
#define BGE_IS_57765_PLUS(sc)       ((sc)->bge_flags & BGE_57765_PLUS)

struct bge_softc {
    struct AnaCard sc_card;
    int sc_waitfails;               /* PHY accesses in a row that did not end */
    int sc_goneSaid;                /* the log has the line about it */
    struct { char dv_xname[16]; } bge_dev;
    bus_space_tag_t bge_btag;
    bus_space_handle_t bge_bhandle;
    struct pci_attach_args bge_pa;
    uint8_t sc_enaddr[ETHER_ADDR_LEN];
    uint16_t sc_product;

    u_int32_t bge_chipid;
    u_int32_t bge_expcap;
    u_int32_t bge_msicap;
    u_int32_t bge_mps;
    u_int32_t bge_expmrq;
    u_int32_t bge_lasttag;
    u_int32_t bge_flags;
    u_int32_t bge_phy_flags;
    u_int32_t bge_mfw_flags;
    u_int32_t bge_sts;
    int bge_phy_addr;
    int bge_flowflags;
    int bge_return_ring_cnt;
    int bge_rx_std_len;
    int bge_stat_ticks;
    int bge_rx_coal_ticks;
    int bge_tx_coal_ticks;
    int bge_rx_max_coal_bds;
    int bge_tx_max_coal_bds;

    /* rings, physically contiguous blocks from AnathemaBGE.cpp */
    struct bge_rx_bd *bge_rx_std_ring;
    uint64_t bge_rx_std_ring_pa;
    struct bge_rx_bd *bge_rx_return_ring;
    uint64_t bge_rx_return_ring_pa;
    struct bge_tx_bd *bge_tx_ring;
    uint64_t bge_tx_ring_pa;
    struct bge_status_block *bge_status_block;
    uint64_t bge_status_block_pa;
    uint8_t *bge_rx_buf[BGE_STD_RX_RING_CNT];
    uint64_t bge_rx_buf_pa[BGE_STD_RX_RING_CNT];
    uint8_t *bge_tx_buf[BGE_TX_RING_CNT];
    uint64_t bge_tx_buf_pa[BGE_TX_RING_CNT];
    uint8_t bge_tx_used[BGE_TX_RING_CNT];   /* bge(4)'s bge_tx_chain[] != NULL */

    int bge_std;                    /* std ring producer */
    u_int16_t bge_rx_saved_considx;
    u_int32_t bge_tx_prodidx;
    u_int32_t bge_tx_saved_considx;
    int bge_txcnt;

    /* ifnet state the port reads */
    int sc_running;                 /* IFF_RUNNING */
    int sc_up;                      /* IFF_UP */
    int sc_promisc;                 /* IFF_PROMISC */
    int sc_allmulti;
    int sc_mcast_cnt;
    uint8_t sc_mcast[BGE_MAX_MCAST][ETHER_ADDR_LEN];
    uint32_t sc_collisions;
    uint32_t sc_ierrors;

    /* mii(4) state for the one PHY */
    int mii_media_sel;              /* selected: BGE_MEDIA_AUTO or a fixed speed */
    int mii_media_sel_fdx;
    int mii_media_status_active;    /* IFM_ACTIVE */
    int mii_media_active;           /* resolved enum bge_media, BGE_MEDIA_NONE if none */
    int mii_fdx;
    int mii_master;
    int mii_flow;                   /* BGE_FLOW_* resolved */
    int mii_loop;
    int mii_ticks;
    int mii_anegticks;
    int mii_capabilities;
    int mii_extcapabilities;
    int mii_prev_active, mii_prev_status, mii_prev_fdx;

    /* the IOKit side */
    void *sc_ctx;
    void (*sc_input)(void *ctx, const uint8_t *data, int len, int csum);
    void (*sc_txdone)(void *ctx);
    void (*sc_busmaster)(void *ctx, int on);    /* PCI bus mastering: on only while the chip has our addresses */
    void (*sc_linkchg)(void *ctx);
};

/* bge.cpp (port of if_bge.c) */
const char *bge_chipname(struct bge_softc *sc);
int bge_attach_chip(struct bge_softc *sc);
bool bge_begin(struct bge_softc *sc, uint32_t milliseconds);
int bge_init(struct bge_softc *sc);
int bge_recover(struct bge_softc *sc);
void bge_fault(struct bge_softc *sc);
void bge_stop(struct bge_softc *sc, int softonly);
int bge_intr(struct bge_softc *sc);
void bge_tick(struct bge_softc *sc);
void bge_iff(struct bge_softc *sc);
void bge_txeof(struct bge_softc *sc);
int bge_encap(struct bge_softc *sc, int len, int *txinc);
void bge_tx_commit(struct bge_softc *sc, int txinc);
int bge_tx_space(struct bge_softc *sc, int txinc);
void bge_ifmedia_upd(struct bge_softc *sc);
int bge_miibus_readreg(struct bge_softc *sc, int phy, int reg);
void bge_miibus_writereg(struct bge_softc *sc, int phy, int reg, int val);
void bge_miibus_statchg(struct bge_softc *sc);

/* brgphy.cpp (port of brgphy.c and the mii_physubr.c helpers it uses) */
void brgphy_attach(struct bge_softc *sc);
int brgphy_service(struct bge_softc *sc, int cmd);
void brgphy_reset(struct bge_softc *sc);

#endif
