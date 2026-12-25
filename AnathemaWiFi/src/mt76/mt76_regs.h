/* SPDX-License-Identifier: ISC */
/*
 * Registers of the MediaTek MT7921/MT7922 (connac2) PCIe Wi-Fi chips, and how BAR0 reaches them.
 *
 * Ported from Linux v6.18.67 drivers/net/wireless/mediatek/mt76: mt792x_regs.h (Copyright (C) 2023 MediaTek Inc.),
 * mt7921/regs.h (Copyright (C) 2020 MediaTek Inc.), mt7921/pci.c (the register map, Copyright (C) 2020 MediaTek
 * Inc.) and dma.h (Copyright (C) 2016 Felix Fietkau <nbd@nbd.name>); each is SPDX ISC there. Reduced to what the
 * backend uses; names kept so the two can be compared.
 *
 * Permission to use, copy, modify, and/or distribute this software for any purpose with or without fee is hereby
 * granted, provided that the above copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES WITH REGARD TO THIS SOFTWARE INCLUDING
 * ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY SPECIAL,
 * DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS,
 * WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE
 * USE OR PERFORMANCE OF THIS SOFTWARE.
 */
#ifndef ANX_MT76_REGS_H
#define ANX_MT76_REGS_H
#include <stdint.h>

#define MT_BIT(n)			(1u << (n))
#define MT_GENMASK(h, l)		((0xffffffffu << (l)) & (0xffffffffu >> (31 - (h))))
#define MT_SHIFT(mask)			(__builtin_ctz(mask))
#define MT_PREP(mask, v)		(((uint32_t)(v) << MT_SHIFT(mask)) & (mask))
#define MT_GET(mask, v)			(((uint32_t)(v) & (mask)) >> MT_SHIFT(mask))

/* addresses below 1 MiB are BAR0 offsets; above, the chip's bus: a fixed window, or the L1 remap window */
struct mt76_reg_map {
	uint32_t phys, maps, size;
};
static const struct mt76_reg_map mt7921_fixed_map[] = {
	{ 0x820d0000, 0x30000, 0x10000 }, /* WF_LMAC_TOP (WF_WTBLON) */
	{ 0x820ed000, 0x24800, 0x00800 }, /* WF_LMAC_TOP BN0 (WF_MIB) */
	{ 0x820e4000, 0x21000, 0x00400 }, /* WF_LMAC_TOP BN0 (WF_TMAC) */
	{ 0x820e7000, 0x21e00, 0x00200 }, /* WF_LMAC_TOP BN0 (WF_DMA) */
	{ 0x820eb000, 0x24200, 0x00400 }, /* WF_LMAC_TOP BN0 (WF_LPON) */
	{ 0x820e2000, 0x20800, 0x00400 }, /* WF_LMAC_TOP BN0 (WF_AGG) */
	{ 0x820e3000, 0x20c00, 0x00400 }, /* WF_LMAC_TOP BN0 (WF_ARB) */
	{ 0x820e5000, 0x21400, 0x00800 }, /* WF_LMAC_TOP BN0 (WF_RMAC) */
	{ 0x00400000, 0x80000, 0x10000 }, /* WF_MCU_SYSRAM */
	{ 0x00410000, 0x90000, 0x10000 }, /* WF_MCU_SYSRAM (configure register) */
	{ 0x40000000, 0x70000, 0x10000 }, /* WF_UMAC_SYSRAM */
	{ 0x54000000, 0x02000, 0x01000 }, /* WFDMA PCIE0 MCU DMA0 */
	{ 0x55000000, 0x03000, 0x01000 }, /* WFDMA PCIE0 MCU DMA1 */
	{ 0x58000000, 0x06000, 0x01000 }, /* WFDMA PCIE1 MCU DMA0 (MEM_DMA) */
	{ 0x59000000, 0x07000, 0x01000 }, /* WFDMA PCIE1 MCU DMA1 */
	{ 0x7c000000, 0xf0000, 0x10000 }, /* CONN_INFRA */
	{ 0x7c020000, 0xd0000, 0x10000 }, /* CONN_INFRA, WFDMA */
	{ 0x7c060000, 0xe0000, 0x10000 }, /* CONN_INFRA, conn_host_csr_top */
	{ 0x80020000, 0xb0000, 0x10000 }, /* WF_TOP_MISC_OFF */
	{ 0x81020000, 0xc0000, 0x10000 }, /* WF_TOP_MISC_ON */
	{ 0x820c0000, 0x08000, 0x04000 }, /* WF_UMAC_TOP (PLE) */
	{ 0x820c8000, 0x0c000, 0x02000 }, /* WF_UMAC_TOP (PSE) */
	{ 0x820cc000, 0x0e000, 0x01000 }, /* WF_UMAC_TOP (PP) */
	{ 0x820cd000, 0x0f000, 0x01000 }, /* WF_MDP_TOP */
	{ 0x74030000, 0x10000, 0x10000 }, /* PCIE_MAC_IREG */
	{ 0x820ce000, 0x21c00, 0x00200 }, /* WF_LMAC_TOP (WF_SEC) */
	{ 0x820cf000, 0x22000, 0x01000 }, /* WF_LMAC_TOP (WF_PF) */
	{ 0x820e0000, 0x20000, 0x00400 }, /* WF_LMAC_TOP BN0 (WF_CFG) */
	{ 0x820e1000, 0x20400, 0x00200 }, /* WF_LMAC_TOP BN0 (WF_TRB) */
	{ 0x820e9000, 0x23400, 0x00200 }, /* WF_LMAC_TOP BN0 (WF_WTBLOFF) */
	{ 0x820ea000, 0x24000, 0x00200 }, /* WF_LMAC_TOP BN0 (WF_ETBF) */
	{ 0x820ec000, 0x24600, 0x00200 }, /* WF_LMAC_TOP BN0 (WF_INT) */
	{ 0x820f0000, 0xa0000, 0x00400 }, /* WF_LMAC_TOP BN1 (WF_CFG) */
	{ 0x820f1000, 0xa0600, 0x00200 }, /* WF_LMAC_TOP BN1 (WF_TRB) */
	{ 0x820f2000, 0xa0800, 0x00400 }, /* WF_LMAC_TOP BN1 (WF_AGG) */
	{ 0x820f3000, 0xa0c00, 0x00400 }, /* WF_LMAC_TOP BN1 (WF_ARB) */
	{ 0x820f4000, 0xa1000, 0x00400 }, /* WF_LMAC_TOP BN1 (WF_TMAC) */
	{ 0x820f5000, 0xa1400, 0x00800 }, /* WF_LMAC_TOP BN1 (WF_RMAC) */
	{ 0x820f7000, 0xa1e00, 0x00200 }, /* WF_LMAC_TOP BN1 (WF_DMA) */
	{ 0x820f9000, 0xa3400, 0x00200 }, /* WF_LMAC_TOP BN1 (WF_WTBLOFF) */
	{ 0x820fa000, 0xa4000, 0x00200 }, /* WF_LMAC_TOP BN1 (WF_ETBF) */
	{ 0x820fb000, 0xa4200, 0x00400 }, /* WF_LMAC_TOP BN1 (WF_LPON) */
	{ 0x820fc000, 0xa4600, 0x00200 }, /* WF_LMAC_TOP BN1 (WF_INT) */
	{ 0x820fd000, 0xa4800, 0x00800 }, /* WF_LMAC_TOP BN1 (WF_MIB) */
};
/* the L1 remap window: MT_HIF_REMAP_L1 takes the high half of the address, the window shows that 64 KiB */
#define MT_HIF_REMAP_L1			0xfe24c
#define MT_HIF_REMAP_L1_MASK		MT_GENMASK(15, 0)
#define MT_HIF_REMAP_BASE_L1		0x40000

/* the queues the chip keeps frames in until they are sent: for each of 4 access classes a bit for each station, set
 * while that queue is empty (mt792x_queues_acq() reads them) */
#define MT_PLE_AC_QEMPTY(n)		(0x820c0500 + 0x40 * (n))

/* WFDMA0: the host's DMA engine */
#define MT_WFDMA0_BASE			0xd4000
#define MT_WFDMA0(ofs)			(MT_WFDMA0_BASE + (ofs))
#define MT_WFDMA0_RST			MT_WFDMA0(0x100)
#define MT_WFDMA0_RST_LOGIC_RST		MT_BIT(4)
#define MT_WFDMA0_RST_DMASHDL_ALL_RST	MT_BIT(5)
#define MT_MCU_CMD			MT_WFDMA0(0x1f0)
#define MT_MCU_CMD_WAKE_RX_PCIE		MT_BIT(0)
#define MT_MCU2HOST_SW_INT_ENA		MT_WFDMA0(0x1f4)
#define MT_WFDMA0_HOST_INT_STA		MT_WFDMA0(0x200)
#define MT_WFDMA0_HOST_INT_ENA		MT_WFDMA0(0x204)
#define MT_WFDMA0_GLO_CFG		MT_WFDMA0(0x208)
#define MT_WFDMA0_GLO_CFG_TX_DMA_EN	MT_BIT(0)
#define MT_WFDMA0_GLO_CFG_TX_DMA_BUSY	MT_BIT(1)
#define MT_WFDMA0_GLO_CFG_RX_DMA_EN	MT_BIT(2)
#define MT_WFDMA0_GLO_CFG_RX_DMA_BUSY	MT_BIT(3)
#define MT_WFDMA0_GLO_CFG_DMA_SIZE	MT_GENMASK(5, 4)
#define MT_WFDMA0_GLO_CFG_TX_WB_DDONE	MT_BIT(6)
#define MT_WFDMA0_GLO_CFG_FIFO_DIS_CHECK	MT_BIT(11)
#define MT_WFDMA0_GLO_CFG_FIFO_LITTLE_ENDIAN	MT_BIT(12)
#define MT_WFDMA0_GLO_CFG_RX_WB_DDONE	MT_BIT(13)
#define MT_WFDMA0_GLO_CFG_CSR_DISP_BASE_PTR_CHAIN_EN MT_BIT(15)
#define MT_WFDMA0_GLO_CFG_OMIT_RX_INFO_PFET2	MT_BIT(21)
#define MT_WFDMA0_GLO_CFG_OMIT_RX_INFO	MT_BIT(27)
#define MT_WFDMA0_GLO_CFG_OMIT_TX_INFO	MT_BIT(28)
#define MT_WFDMA0_GLO_CFG_CLK_GAT_DIS	MT_BIT(30)
#define MT_WFDMA0_RST_DTX_PTR		MT_WFDMA0(0x20c)
#define MT_WFDMA0_RST_DRX_PTR		MT_WFDMA0(0x280)
#define MT_WFDMA0_GLO_CFG_EXT0		MT_WFDMA0(0x2b0)
#define MT_WFDMA0_CSR_TX_DMASHDL_ENABLE	MT_BIT(6)
#define MT_WFDMA0_PRI_DLY_INT_CFG0	MT_WFDMA0(0x2f0)
#define MT_WFDMA0_TX_RING_EXT_CTRL(n)	MT_WFDMA0(0x600 + (n) * 4)
#define MT_WFDMA0_RX_RING_EXT_CTRL(n)	MT_WFDMA0(0x680 + (n) * 4)
#define MT_PREFETCH(base, depth)	((uint32_t)(base) << 16 | (depth))
/* ring registers, 16 bytes each: descriptor base, size, CPU index, DMA index (struct mt76_queue_regs) */
#define MT_TX_RING(n)			MT_WFDMA0(0x300 + (n) * 0x10)
#define MT_RX_RING(n)			MT_WFDMA0(0x500 + (n) * 0x10)

/* rings the MT7921 uses */
#define MT7921_TXQ_BAND0		0	/* data and management */
#define MT7921_TXQ_FWDL			16	/* firmware download (raw chunks) */
#define MT7921_TXQ_MCU_WM		17	/* commands to the firmware */
#define MT7921_RXQ_MCU_WM		0	/* events until the firmware runs */
#define MT7921_RXQ_DATA			2	/* frames, TX reports */
#define MT7921_RXQ_MCU_WM2		4	/* events from the running firmware */

/* host interrupt bits */
#define MT_INT_RX_DONE(n)		((n) == 4 ? MT_BIT(22) : (n) == 5 ? MT_BIT(23) : MT_BIT(n))
#define MT_INT_TX_DONE_BAND0		MT_BIT(4)
#define MT_INT_TX_DONE_FWDL		MT_BIT(26)
#define MT_INT_TX_DONE_MCU_WM		MT_BIT(27)
#define MT_INT_MCU_CMD			MT_BIT(29)

/* DMA descriptor (struct mt76_desc: buf0, ctrl, buf1, info) */
#define MT_DMA_CTL_SD_LEN1		MT_GENMASK(13, 0)
#define MT_DMA_CTL_LAST_SEC1		MT_BIT(14)
#define MT_DMA_CTL_SD_LEN0		MT_GENMASK(29, 16)
#define MT_DMA_CTL_LAST_SEC0		MT_BIT(30)
#define MT_DMA_CTL_DMA_DONE		MT_BIT(31)

/* the chip's other blocks */
#define MT_WFDMA_DUMMY_CR		0x54000120
#define MT_WFDMA_NEED_REINIT		MT_BIT(1)
#define MT_SWDEF_MODE			0x41f23c
#define MT_SWDEF_NORMAL_MODE		0
#define MT_TOP_LPCR_HOST_BAND0		0x18060010
#define MT_TOP_LPCR_HOST_FW_OWN		MT_BIT(0)
#define MT_TOP_LPCR_HOST_DRV_OWN	MT_BIT(1)
#define MT_HW_BOUND			0x70010020
#define MT_HW_CHIPID			0x70010200
#define MT_HW_REV			0x70010204
#define MT_WFSYS_SW_RST_B		0x18000140
#define WFSYS_SW_RST_B			MT_BIT(0)
#define WFSYS_SW_INIT_DONE		MT_BIT(4)
#define MT_PCIE_MAC_INT_ENABLE		0x10188
#define MT_PCIE_MAC_PM			0x10194
#define MT_PCIE_MAC_PM_L0S_DIS		MT_BIT(8)
#define MT_DMASHDL_SW_CONTROL		0x7c026004
#define MT_DMASHDL_DMASHDL_BYPASS	MT_BIT(28)
#define MT_CONN_ON_LPCTL		0x7c060010
#define PCIE_LPCR_HOST_SET_OWN		MT_BIT(0)
#define PCIE_LPCR_HOST_CLR_OWN		MT_BIT(1)
#define PCIE_LPCR_HOST_OWN_SYNC		MT_BIT(2)
#define MT_CONN_ON_MISC			0x7c0600f0
#define MT_TOP_MISC2_FW_PWR_ON		MT_BIT(0)
#define MT_TOP_MISC2_FW_N9_RDY		MT_GENMASK(1, 0)

/* the MAC, set up once the firmware runs (mt7921_mac_init, mt792x_mac_init_band) */
#define MT_MDP_DCR0			0x820cd000
#define MT_MDP_DCR0_DAMSDU_EN		MT_BIT(15)
#define MT_MDP_DCR0_RX_HDR_TRANS_EN	MT_BIT(19)
#define MT_MDP_DCR1			0x820cd004
#define MT_MDP_DCR1_MAX_RX_LEN		MT_GENMASK(15, 3)
#define MT_WTBL_UPDATE			0x820d4230
#define MT_WTBL_UPDATE_WLAN_IDX		MT_GENMASK(9, 0)
#define MT_WTBL_UPDATE_ADM_COUNT_CLEAR	MT_BIT(12)
#define MT_WTBL_UPDATE_BUSY		MT_BIT(31)
#define MT_WF_TMAC_BASE(band)		((band) ? 0x820f4000 : 0x820e4000)
#define MT_TMAC_CTCR0(band)		(MT_WF_TMAC_BASE(band) + 0x0f4)
#define MT_TMAC_CTCR0_INS_DDLMT_REFTIME	MT_GENMASK(5, 0)
#define MT_TMAC_CTCR0_INS_DDLMT_EN	MT_BIT(17)
#define MT_TMAC_CTCR0_INS_DDLMT_VHT_SMPDU_EN	MT_BIT(18)
#define MT_TMAC_CDTR(band)		(MT_WF_TMAC_BASE(band) + 0x090)
#define MT_TMAC_ODTR(band)		(MT_WF_TMAC_BASE(band) + 0x094)
#define MT_TIMEOUT_VAL_PLCP		MT_GENMASK(15, 0)
#define MT_TIMEOUT_VAL_CCA		MT_GENMASK(31, 16)
#define MT_TMAC_ICR0(band)		(MT_WF_TMAC_BASE(band) + 0x0a4)
#define MT_IFS_EIFS			MT_GENMASK(8, 0)
#define MT_IFS_RIFS			MT_GENMASK(14, 10)
#define MT_IFS_SIFS			MT_GENMASK(22, 16)
#define MT_IFS_SLOT			MT_GENMASK(30, 24)
#define MT_AGG_ACR0(band)		(((band) ? 0x820f2000 : 0x820e2000) + 0x084)
#define MT_AGG_ACR_CFEND_RATE		MT_GENMASK(13, 0)
#define MT792x_CFEND_RATE_DEFAULT	0x49	/* OFDM 24M */
#define MT792x_CFEND_RATE_11B		0x03	/* 11B LP, 11M */
#define MT_ARB_SCR(band)		(((band) ? 0x820f3000 : 0x820e3000) + 0x080)
#define MT_ARB_SCR_TX_DISABLE		MT_BIT(8)
#define MT_ARB_SCR_RX_DISABLE		MT_BIT(9)
#define MT_WF_RMAC_BASE(band)		((band) ? 0x820f5000 : 0x820e5000)
#define MT_WF_RMAC_MIB_TIME0(band)	(MT_WF_RMAC_BASE(band) + 0x03c4)
#define MT_WF_RMAC_MIB_AIRTIME0(band)	(MT_WF_RMAC_BASE(band) + 0x0380)
#define MT_WF_RMAC_MIB_RXTIME_EN	MT_BIT(30)
#define MT_WF_MIB_BASE(band)		((band) ? 0x820fd000 : 0x820ed000)
#define MT_MIB_SCR1(band)		(MT_WF_MIB_BASE(band) + 0x004)
#define MT_MIB_TXDUR_EN			MT_BIT(8)
#define MT_MIB_RXDUR_EN			MT_BIT(9)
#define MT_DMA_DCR0(band)		((band) ? 0x820f7000 : 0x820e7000)
#define MT_DMA_DCR0_MAX_RX_LEN		MT_GENMASK(15, 3)
#define MT_DMA_DCR0_RXD_G5_EN		MT_BIT(23)
#define MT_WTBLOFF_TOP_RSCR(band)	(((band) ? 0x820f9000 : 0x820e9000) + 0x008)
#define MT_WTBLOFF_TOP_RSCR_RCPI_MODE	MT_GENMASK(31, 30)
#define MT_WTBLOFF_TOP_RSCR_RCPI_PARAM	MT_GENMASK(25, 24)

#endif /* ANX_MT76_REGS_H */
