/* Register map for Intel's gigabit MACs: the 82540EM, 82574L and the PCH-integrated LAN (I217/I218 on Lynx Point,
 * I219 on Sunrise Point and Cannon Point). Offsets and bit meanings come from Intel's public datasheets (PCI/PCI-X Family, 82574 GbE
 * Controller Family, Intel 8/9-Series and 100/300-Series PCH datasheets, I217/I218/I219 PHY datasheets). The names
 * follow the datasheets so they can be looked up there. */
#pragma once

/* ---- MAC registers (BAR0) */
#define R_CTRL      0x00000
#define R_STATUS    0x00008
#define R_EECD      0x00010   /* 82574: EEPROM control. PCH: FEXTNVM6 (same offset, different meaning) */
#define R_FEXTNVM6  0x00010
#define R_EERD      0x00014
#define R_CTRL_EXT  0x00018
#define R_MDIC      0x00020
#define R_FEXTNVM4  0x00024
#define R_FEXTNVM   0x00028
#define R_FCAL      0x00028   /* 82574 only (PCH has FEXTNVM here) */
#define R_FCAH      0x0002C
#define R_FCT       0x00030
#define R_KUMCTRLSTA 0x00034
#define R_FEXTNVM3  0x0003C
#define R_VET       0x00038
#define R_ICR       0x000C0
#define R_ITR       0x000C4
#define R_ICS       0x000C8
#define R_IMS       0x000D0
#define R_IMC       0x000D8
#define R_IAM       0x000E0
#define R_FEXTNVM7  0x000E4
#define R_RCTL      0x00100
#define R_FCTTV     0x00170
#define R_TCTL      0x00400
#define R_TIPG      0x00410
#define R_EXTCNF_CTRL 0x00F00
#define R_PHY_CTRL  0x00F10
#define R_IOSFPC    0x00F28
#define R_EECD_AUTO_RD (1u << 9)
#define R_PBA       0x01000
#define R_PBECCSTS  0x0100C
#define R_FCRTL     0x02160
#define R_FCRTH     0x02168
#define R_RDBAL     0x02800
#define R_RDBAH     0x02804
#define R_RDLEN     0x02808
#define R_RDH       0x02810
#define R_RDT       0x02818
#define R_RDTR      0x02820
#define R_RXDCTL    0x02828
#define R_RADV      0x0282C
#define R_TDBAL     0x03800
#define R_TDBAH     0x03804
#define R_TDLEN     0x03808
#define R_TDH       0x03810
#define R_TDT       0x03818
#define R_TIDV      0x03820
#define R_TXDCTL0   0x03828
#define R_TADV      0x0382C
#define R_TARC0     0x03840
#define R_TXDCTL1   0x03928
#define R_TARC1     0x03940
#define R_RXCSUM    0x05000
#define R_RFCTL     0x05008
#define R_MTA       0x05200
#define R_RAL0      0x05400
#define R_RAH0      0x05404
#define R_H2ME      0x05B50
#define R_FWSM      0x05B54
#define R_FEXTNVM9  0x05BB4
#define R_FEXTNVM11 0x05BBC

/* statistics, clear on read */
#define R_CRCERRS   0x04000
#define R_ALGNERRC  0x04004
#define R_RXERRC    0x0400C
#define R_MPC       0x04010
#define R_SCC       0x04014
#define R_ECOL      0x04018
#define R_MCC       0x0401C
#define R_LATECOL   0x04020
#define R_COLC      0x04028
#define R_RNBC      0x040A0
#define R_RUC       0x040A4
#define R_ROC       0x040AC
#define R_GPRC      0x04074
#define R_GPTC      0x04080
#define R_STATS_END 0x04100

/* CTRL */
#define CTRL_FD            (1u << 0)
#define CTRL_GIO_MASTER_DIS (1u << 2)
#define CTRL_ASDE          (1u << 5)
#define CTRL_SLU           (1u << 6)
#define CTRL_SPD_100       (1u << 8)
#define CTRL_SPD_1000      (2u << 8)
#define CTRL_SPD_MASK      (3u << 8)
#define CTRL_FRCSPD        (1u << 11)
#define CTRL_FRCDPX        (1u << 12)
#define CTRL_LANPHYPC_OVR  (1u << 16)
#define CTRL_LANPHYPC_VAL  (1u << 17)
#define CTRL_MEHE          (1u << 19)
#define CTRL_RST           (1u << 26)
#define CTRL_RFCE          (1u << 27)
#define CTRL_TFCE          (1u << 28)
#define CTRL_VME           (1u << 30)
#define CTRL_PHY_RST       (1u << 31)

/* STATUS */
#define STATUS_FD          (1u << 0)
#define STATUS_LU          (1u << 1)
#define STATUS_TXOFF       (1u << 4)   /* paused by the other side */
#define STATUS_SPEED_MASK  (3u << 6)
#define STATUS_SPEED_100   (1u << 6)
#define STATUS_SPEED_1000  (2u << 6)
#define STATUS_LAN_INIT_DONE (1u << 9)
#define STATUS_PHYRA       (1u << 10)
#define STATUS_GIO_MASTER_EN (1u << 19)

/* The PCI 82540 and PCIe 82574 use different EERD layouts. */
#define EERD_82540_DONE       (1u << 4)
#define EERD_82540_ADDR_SHIFT 8
#define EERD_START         (1u << 0)
#define EERD_DONE          (1u << 1)
#define EERD_ADDR_SHIFT    2
#define EERD_DATA_SHIFT    16

/* CTRL_EXT */
#define CTRL_EXT_LPCD      (1u << 2)
#define CTRL_EXT_FORCE_SMBUS (1u << 11)
#define CTRL_EXT_SPD_BYPS  (1u << 15)
#define CTRL_EXT_BIT22     (1u << 22)   /* datasheet: must be set by software (DMA dynamic gating enable) */
#define CTRL_EXT_DRV_LOAD  (1u << 28)

/* MDIC */
#define MDIC_DATA_MASK     0xFFFFu
#define MDIC_REG_SHIFT     16
#define MDIC_PHY_SHIFT     21
#define MDIC_OP_WRITE      (1u << 26)
#define MDIC_OP_READ       (2u << 26)
#define MDIC_READY         (1u << 28)
#define MDIC_ERROR         (1u << 30)

/* KUMCTRLSTA (Kumeran, the MAC <-> PHY in-band link of the PCH parts) */
#define KUM_OFFSET_SHIFT   16
#define KUM_REN            (1u << 21)
#define KUM_K1_CONFIG      0x7
#define KUM_K1_ENABLE      0x0002
#define KUM_TIMEOUTS       0x4
#define KUM_INBAND_PARAM   0x9

/* ICR / IMS */
#define ICR_INT_ASSERTED   (1u << 31)   /* PCIe only */
#define INT_TXDW           (1u << 0)
#define INT_LSC            (1u << 2)
#define INT_RXSEQ          (1u << 3)
#define INT_RXDMT0         (1u << 4)
#define INT_RXO            (1u << 6)
#define INT_RXT0           (1u << 7)
#define INT_ENABLE_MASK    (INT_TXDW | INT_LSC | INT_RXSEQ | INT_RXDMT0 | INT_RXO | INT_RXT0)

/* RCTL */
#define RCTL_EN            (1u << 1)
#define RCTL_SBP           (1u << 2)
#define RCTL_UPE           (1u << 3)
#define RCTL_MPE           (1u << 4)
#define RCTL_LPE           (1u << 5)
#define RCTL_RDMTS_HALF    (0u << 8)
#define RCTL_MO_SHIFT      12
#define RCTL_BAM           (1u << 15)
#define RCTL_SZ_2048       (0u << 16)
#define RCTL_SECRC         (1u << 26)

/* TCTL */
#define TCTL_EN            (1u << 1)
#define TCTL_PSP           (1u << 3)
#define TCTL_CT_SHIFT      4
#define TCTL_COLD_SHIFT    12
#define TCTL_RTLC          (1u << 24)
#define TCTL_MULR          (1u << 28)

/* TXDCTL / RXDCTL */
#define TXDCTL_PTHRESH_MASK 0x0000003Fu
#define TXDCTL_WTHRESH_MASK 0x003F0000u
#define TXDCTL_GRAN        (1u << 24)
#define TXDCTL_BIT22       (1u << 22)   /* datasheet: must be 1 */
#define TXDCTL_COUNT_DESC  (1u << 22)

/* RXCSUM */
#define RXCSUM_IPOFL       (1u << 8)
#define RXCSUM_TUOFL       (1u << 9)

/* RFCTL */
#define RFCTL_NFSW_DIS     (1u << 6)
#define RFCTL_NFSR_DIS     (1u << 7)
#define RFCTL_IPV6_EX_DIS  (1u << 16)
#define RFCTL_NEW_IPV6_EXT_DIS (1u << 17)

/* RAH */
#define RAH_AV             (1u << 31)

/* EXTCNF_CTRL */
#define EXTCNF_SWFLAG      (1u << 5)    /* PCH: software owns the PHY/NVM. 82574: MDIO software ownership */

/* PHY_CTRL (MAC side power policy for the PHY) */
#define PHY_CTRL_D0A_LPLU  (1u << 1)
#define PHY_CTRL_NOND0A_LPLU (1u << 2)
#define PHY_CTRL_NOND0A_GBE_DIS (1u << 3)
#define PHY_CTRL_GBE_DIS   (1u << 6)

/* FWSM / H2ME (management engine handshake) */
#define FWSM_RSPCIPHY      (1u << 6)    /* 0: the ME blocks PHY resets */
#define FWSM_ULP_CFG_DONE  (1u << 10)
#define FWSM_FW_VALID      (1u << 15)
#define H2ME_ULP           (1u << 11)
#define H2ME_ENFORCE       (1u << 12)

/* FEXTNVM3 / 4 / 6 / 7 / 11 */
#define FEXTNVM3_PHY_CFG_CNT_MASK  (3u << 26)
#define FEXTNVM3_PHY_CFG_CNT_50MS  (1u << 26)
#define FEXTNVM4_BEACON_MASK   0x7u
#define FEXTNVM4_BEACON_8US    0x7u
#define FEXTNVM6_REQ_PLL_CLK   (1u << 8)
#define FEXTNVM6_K1_ENTRY_COND (1u << 9)
#define FEXTNVM7_DIS_SMB_PERST (1u << 5)
#define FEXTNVM11_DIS_MULR_FIX (1u << 13)

/* TARC0 (SPT Tx hang erratum: two outstanding requests instead of three) */
#define TARC0_CB_MULTIQ_MASK   (3u << 28)
#define TARC0_CB_MULTIQ_2REQ   (2u << 28)

#define IOSFPC_SPT_HANG_FIX 0x00010000u
#define PBECCSTS_ECC_EN    (1u << 16)

/* ---- PHY registers. PHY_REG(page, reg) as the PCH PHY datasheets number them */
#define PHY_REG(page, reg)  (((page) << 5) | ((reg) & 0x1F))
#define PHY_PAGE(r)         ((r) >> 5)
#define PHY_OFF(r)          ((r) & 0x1F)

#define MII_BMCR        0x00
#define MII_BMSR        0x01
#define MII_PHYID1      0x02
#define MII_PHYID2      0x03
#define MII_ANAR        0x04
#define MII_ANLPAR      0x05
#define MII_GTCR        0x09   /* 1000BASE-T control */
#define MII_GTSR        0x0A

#define BMCR_RESET      0x8000
#define BMCR_ANENABLE   0x1000
#define BMCR_ANRESTART  0x0200
#define BMSR_LSTATUS    0x0004
#define BMSR_ANEGDONE   0x0020
#define ANAR_SEL_8023   0x0001
#define ANAR_10HD       0x0020
#define ANAR_10FD       0x0040
#define ANAR_100HD      0x0080
#define ANAR_100FD      0x0100
#define ANAR_PAUSE      0x0400
#define ANAR_ASM_PAUSE  0x0800
#define GTCR_1000FD     0x0200

/* PCH PHY (82577 family register set, used by I217/I218/I219) */
#define HV_PAGE_SELECT  0x1F      /* written as page << 5 */
#define HV_PAGE_SHIFT   5
#define HV_PHY_ADDR     2         /* pages below 768 */
#define HV_PHY_ADDR_HI  1         /* pages 768 and up */
#define HV_PAGE_BASE_HI 768
#define HV_OEM_BITS     PHY_REG(0, 25)
#define HV_OEM_LPLU     0x0004    /* low power link up: negotiate the slowest speed */
#define HV_OEM_GBE_DIS  0x0040
#define HV_OEM_RESTART_AN 0x0400
#define HV_PM_CTRL      PHY_REG(770, 17)
#define HV_PM_CTRL_K1_ENABLE 0x4000
#define HV_SMB_CTRL     PHY_REG(769, 23)
#define HV_SMB_FORCE    0x0001
#define I218_ULP_CONFIG1 PHY_REG(779, 16)
#define ULP_START       0x0001
#define ULP_IND         0x0004
#define ULP_STICKY      0x0010
#define ULP_INBAND_EXIT 0x0020
#define ULP_WOL_HOST    0x0040
#define ULP_RESET_TO_SMBUS 0x0100
#define ULP_EN_ULP_LANPHYPC 0x0400
#define ULP_DIS_CLR_STICKY  0x0800
#define ULP_DIS_SMB_PERST   0x1000

/* ---- descriptors (legacy format) */
struct RxDesc {
    volatile uint64_t addr;
    volatile uint16_t length;
    volatile uint16_t csum;
    volatile uint8_t  status;
    volatile uint8_t  errors;
    volatile uint16_t special;
} __attribute__((packed));

struct TxDesc {
    volatile uint64_t addr;
    volatile uint16_t length;
    volatile uint8_t  cso;
    volatile uint8_t  cmd;
    volatile uint8_t  status;
    volatile uint8_t  css;
    volatile uint16_t special;
} __attribute__((packed));

#define RXS_DD     0x01
#define RXS_EOP    0x02
#define RXS_IXSM   0x04
#define RXS_UDPCS  0x10
#define RXS_TCPCS  0x20
#define RXS_IPCS   0x40
#define RXE_CE     0x01
#define RXE_SE     0x02
#define RXE_SEQ    0x04
#define RXE_CXE    0x10
#define RXE_TCPE   0x20
#define RXE_IPE    0x40
#define RXE_RXE    0x80
#define RXE_FRAME  (RXE_CE | RXE_SE | RXE_SEQ | RXE_CXE | RXE_RXE)

#define TXC_EOP    0x01
#define TXC_IFCS   0x02
#define TXC_RS     0x08
#define TXS_DD     0x01
