/* AnathemaBGE: IEEE 802.3 clause 22 MII register numbers and bits that brgphy.cpp needs, written for Anathema from
 * the standard (the names follow the usual BSD spelling so the ported code reads like brgphy.c). */
#ifndef ANATHEMA_BGE_MII_H
#define ANATHEMA_BGE_MII_H

#define MII_BMCR        0x00    /* basic mode control */
#define  BMCR_RESET      0x8000
#define  BMCR_LOOP       0x4000
#define  BMCR_SPEED0     0x2000
#define  BMCR_AUTOEN     0x1000
#define  BMCR_PDOWN      0x0800
#define  BMCR_ISO        0x0400
#define  BMCR_STARTNEG   0x0200
#define  BMCR_FDX        0x0100
#define  BMCR_SPEED1     0x0040
#define  BMCR_S10        0x0000
#define  BMCR_S100       BMCR_SPEED0
#define  BMCR_S1000      BMCR_SPEED1
#define MII_BMSR        0x01    /* basic mode status */
#define  BMSR_100TXFDX   0x4000
#define  BMSR_100TXHDX   0x2000
#define  BMSR_10TFDX     0x1000
#define  BMSR_10THDX     0x0800
#define  BMSR_EXTSTAT    0x0100
#define  BMSR_ACOMP      0x0020
#define  BMSR_LINK       0x0004
#define MII_PHYIDR1     0x02
#define MII_PHYIDR2     0x03
#define MII_ANAR        0x04    /* auto-negotiation advertisement */
#define  ANAR_PAUSE_ASYM 0x0800
#define  ANAR_FC         0x0400
#define  ANAR_TX_FD      0x0100
#define  ANAR_TX         0x0080
#define  ANAR_10_FD      0x0040
#define  ANAR_10         0x0020
#define  ANAR_CSMA       0x0001
#define MII_ANLPAR      0x05    /* link partner ability */
#define MII_100T2CR     0x09    /* 1000BASE-T control */
#define  GTCR_ADV_1000TFDX 0x0200
#define  GTCR_ADV_1000THDX 0x0100
#define MII_100T2SR     0x0a    /* 1000BASE-T status */
#define  GTSR_MS_RES     0x4000
#define MII_EXTSR       0x0f

#endif
