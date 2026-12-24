/* AX88179 / AX88178A hardware definitions for AnathemaAXEN.
 *
 * Written for Anathema. The register numbers and bit values are hardware facts as OpenBSD's axen(4) driver uses
 * them (dev/usb/if_axen.c 1.34 and if_axenreg.h 1.8). No text is taken from if_axenreg.h, which carries a copyright
 * line but no licence grant; see the kext's PROVENANCE notes. */
#pragma once
#include <stdint.h>

/* A command packs the vendor request: wLength in bits 15..12, direction (1 = host to device) in 11..8, bRequest in
 * 7..0. bRequest 1 is the MAC register file (wValue = register, wIndex = byte count), 2 the PHY (wValue = PHY
 * address, wIndex = register), 4 an EEPROM word (wValue = word address). */
#define AX_CMD_LEN(c)           (((c) >> 12) & 0xf)
#define AX_CMD_OUT(c)           (((c) >> 8) & 0xf)
#define AX_CMD_REQ(c)           ((c) & 0xff)

#define AX_CMD_READ1            0x1001
#define AX_CMD_WRITE1           0x1101
#define AX_CMD_READ2            0x2001
#define AX_CMD_WRITE2           0x2101
#define AX_CMD_EEPROM_READ2     0x2004
#define AX_CMD_WRITE5           0x5101
#define AX_CMD_READ6            0x6001
#define AX_CMD_WRITE6           0x6101
#define AX_CMD_WRITE8           0x8101
#define AX_CMD_PHY_READ         0x2002
#define AX_CMD_PHY_WRITE        0x2102

/* MAC registers, one byte wide unless noted */
#define AX_REG_UPLINK           0x02    /* the USB speed the chip is attached at */
#define   AX_UPLINK_FS          0x01
#define   AX_UPLINK_HS          0x02
#define   AX_UPLINK_SS          0x04
#define AX_REG_GENERAL_STATUS   0x03
#define   AX_GS_UA2             0x04    /* clear on the first (UA1) silicon */
#define AX_REG_UNK05            0x05
#define AX_REG_RX_CTL           0x0b    /* 16 bit */
#define   AX_RXCTL_STOP         0x0000
#define   AX_RXCTL_PROMISC      0x0001
#define   AX_RXCTL_ALLMULTI     0x0002
#define   AX_RXCTL_BCAST_AUTO   0x0008
#define   AX_RXCTL_BCAST        0x0010
#define   AX_RXCTL_PHYS_MCAST   0x0020
#define   AX_RXCTL_START        0x0080
#define   AX_RXCTL_DROP_CRCERR  0x0100
#define   AX_RXCTL_IP_ALIGN     0x0200
#define AX_REG_NODE_ID          0x10    /* 6 bytes, the station address */
#define AX_REG_MCAST_HASH       0x16    /* 8 bytes */
#define AX_REG_MEDIUM           0x22    /* 16 bit */
#define   AX_MEDIUM_GIGA        0x0001
#define   AX_MEDIUM_FDX         0x0002
#define   AX_MEDIUM_ONE         0x0004  /* must be written as 1 */
#define   AX_MEDIUM_125MHZ      0x0008
#define   AX_MEDIUM_RXFLOW      0x0010
#define   AX_MEDIUM_TXFLOW      0x0020
#define   AX_MEDIUM_RX_EN       0x0100
#define   AX_MEDIUM_100         0x0200
#define AX_REG_MONITOR          0x24
#define   AX_MONITOR_OFF        0x00
#define   AX_MONITOR_MAGIC      0x04
#define   AX_MONITOR_PME_POL    0x20
#define   AX_MONITOR_PME_TYPE   0x40
#define AX_REG_PHYPWR           0x26    /* 16 bit */
#define   AX_PHYPWR_PHY_RUN     0x0020  /* clear holds the PHY in reset */
#define   AX_PHYPWR_AUTODETACH  0x1000
#define AX_REG_UNK28            0x28
#define AX_REG_RX_QCTRL         0x2e    /* 5 bytes: control, timer low, timer high, buffer KiB - 1, gap */
#define AX_REG_CLOCK            0x33
#define   AX_CLOCK_BCS          0x01
#define   AX_CLOCK_ACS          0x02
#define   AX_CLOCK_ULR          0x08
#define AX_REG_RX_COE           0x34
#define AX_REG_TX_COE           0x35
#define   AX_COE_IPV4           0x01
#define   AX_COE_TCPV4          0x02
#define   AX_COE_UDPV4          0x04
#define   AX_COE_TCPV6          0x20
#define   AX_COE_UDPV6          0x40
#define AX_REG_PAUSE_HIGH       0x54
#define AX_REG_PAUSE_LOW        0x55

#define AX_EEPROM_FLAGS         0x43    /* word: bit 8 set = auto-detach allowed */

/* Bulk-in transfer: frames from the start, each "ee ee" + frame (+ 4-byte FCS on the AX88179) padded to 8 bytes,
 * then one 32-bit header per frame, then a 32-bit trailer: header offset << 16 | header count. */
#define AX_RXHDR_LEN(h)         (((h) >> 16) & 0x1fff)
#define AX_RXHDR_DROP_ERR       (1u << 31)
#define AX_RXHDR_MII_ERR        (1u << 30)
#define AX_RXHDR_CRC_ERR        (1u << 29)
#define AX_RXHDR_MCAST          (1u << 15)
#define AX_RXHDR_RX_OK          (1u << 11)
#define AX_RXHDR_L3_TYPE(h)     (((h) >> 5) & 3)
#define   AX_L3_IPV4            1
#define   AX_L3_IPV6            2
#define AX_RXHDR_L4_TYPE(h)     (((h) >> 2) & 7)
#define   AX_L4_UDP             1
#define   AX_L4_TCP             4
#define AX_RXHDR_L3CSUM_ERR     (1u << 1)
#define AX_RXHDR_L4CSUM_ERR     (1u << 0)

/* Bulk-out transfer: each frame behind an 8-byte header, length then MSS (0: no segmentation). A header of length
 * 0 with the padding flags tells the chip the rest of the transfer is filler. */
#define AX_TXHDR_PAD            0x80008000u

#define AX_INTR_LINK            (1u << 16)  /* in the first 32-bit word of the interrupt packet */

#define AX_PHY_ADDR             3

/* clause 22 PHY registers (IEEE 802.3) and the PHY-specific status register of the RTL8211-style internal PHY */
#define MII_BMCR                0x00
#define   BMCR_RESET            0x8000
#define   BMCR_AUTOEN           0x1000
#define   BMCR_STARTNEG         0x0200
#define MII_BMSR                0x01
#define   BMSR_LINK             0x0004
#define MII_ANAR                0x04
#define   ANAR_10               0x0020
#define   ANAR_10_FD            0x0040
#define   ANAR_TX               0x0080
#define   ANAR_TX_FD            0x0100
#define   ANAR_PAUSE            0x0400
#define   ANAR_ASM_PAUSE        0x0800
#define   ANAR_CSMA             0x0001
#define MII_GTCR                0x09
#define   GTCR_ADV_1000TFDX     0x0200
#define   GTCR_ADV_1000THDX     0x0100
#define MII_PHYSR               0x11
#define   PHYSR_SPEED_MASK      0xc000
#define   PHYSR_SPEED_1000      0x8000
#define   PHYSR_SPEED_100       0x4000
#define   PHYSR_FDX             0x2000
#define   PHYSR_LINK            0x0400
#define MII_PAGE_SELECT         0x1f
