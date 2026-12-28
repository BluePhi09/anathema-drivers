/* rtw88_linked.h: the rings of the RTL8723BE, included by linux/pci.c. SPDX-License-Identifier: BSD-3-Clause
 *
 * Realtek's PCIe cards that rtw88 knows count places in a ring: the driver writes an index, the card writes an index. The RTL8723BE is older:
 * every descriptor names the next one and has an owner bit, and there are no index registers at all. Its registers and the layout of its
 * descriptors are from FreeBSD's rtwn(4) (sys/dev/rtwn/rtl8723b/pci, Copyright (c) 2026 Mir Saheb Ali, Copyright (c) 2026 Ahmad Khalifa;
 * sys/dev/rtwn/pci and rtl8192c/pci, Copyright (c) 2015-2016 Andriy Voskoboinyk; BSD-2-Clause, see THIRD_PARTY.md); the code is ours.
 *
 * Sending: 64 bytes a frame. Words 0 to 9 are the packet descriptor that rtw88 writes in front of the frame, words 10 to 13 the frame's
 * address and the next descriptor's. Receiving: 32 bytes, words 0 to 5 are the frame's description (other cards write it in front of the
 * frame), words 6 and 7 the buffer's address.
 */
#ifndef RTW88_LINKED_H
#define RTW88_LINKED_H

#define LNK_OWN			BIT(31)		/* word 0, both kinds: the card's */
#define LNK_TX_FIRST		BIT(27)
#define LNK_TX_LAST		BIT(26)
#define LNK_RX_LAST_PLACE	BIT(30)
#define LNK_RX_LEN		GENMASK(13, 0)
#define LNK_TX_SIZE		64
#define LNK_RX_SIZE		32
#define LNK_RX_STATUS		24
#define LNK_HEADROOM		64		/* room in front of a received frame, so that its description can stand there as on other cards */

/* bits of RTK_PCI_CTRL: the low byte says "look at this queue", the next one stops queues, the last one is the burst size */
#define LNK_DMA_STOP		(RTK_PCI_CTRL + 1)
#define LNK_DMA_BURST		0x77

struct rtw88_lnk_tx {
	__le32 w[7];
	__le16 buf_len, w7_hi;
	__le32 w8, w9;
	__le32 buf, buf_hi, next, next_hi;
	__le32 unused[2];
};

struct rtw88_lnk_rx {
	__le32 w[6];
	__le32 buf, buf_hi;
};

/* where a ring's address goes, and the bit that makes the card look at it. No command queue: this firmware takes commands by registers */
static const struct { u16 desa; u8 kick; } rtw88_lnk_q[RTK_MAX_TX_QUEUE_NUM] = {
	[RTW_TX_QUEUE_BK]	= { 0x338, 0 },
	[RTW_TX_QUEUE_BE]	= { 0x330, 1 },
	[RTW_TX_QUEUE_VI]	= { 0x328, 2 },
	[RTW_TX_QUEUE_VO]	= { 0x320, 3 },
	[RTW_TX_QUEUE_BCN]	= { 0x308, 4 },
	[RTW_TX_QUEUE_MGMT]	= { 0x318, 6 },
	[RTW_TX_QUEUE_HI0]	= { 0x310, 7 },
};
#define LNK_RX_DESA		0x340

static inline bool rtw88_linked(struct rtw_dev *rtwdev)
{
	return rtwdev->chip->id == RTW_CHIP_TYPE_8723B;
}

static inline struct rtw88_lnk_tx *rtw88_lnk_tx(struct rtw_pci_tx_ring *ring, u32 i)
{
	return (struct rtw88_lnk_tx *)(ring->r.head + i * LNK_TX_SIZE);
}

/* a ring with nothing in it, closed to a circle */
static void rtw88_lnk_tx_empty(struct rtw_pci_tx_ring *ring)
{
	BUILD_BUG_ON(sizeof(struct rtw88_lnk_tx) != LNK_TX_SIZE || sizeof(struct rtw88_lnk_rx) != LNK_RX_SIZE);

	memset(ring->r.head, 0, ring->r.len * LNK_TX_SIZE);
	for (u32 i = 0; i < ring->r.len; i++)
		rtw88_lnk_tx(ring, i)->next = cpu_to_le32(ring->r.dma + (i + 1) % ring->r.len * LNK_TX_SIZE);
	ring->r.rp = 0;
	ring->r.wp = 0;
}

/* Everything but the owner bit; head = the 40 bytes rtw88 has written. The owner's place is another flag of the newer cards */
static void rtw88_lnk_tx_fill(struct rtw88_lnk_tx *d, const void *head, u32 head_len, dma_addr_t frame, u32 len)
{
	__le32 next = d->next, w0;

	WRITE_ONCE(d->w[0], 0);
	memcpy(&w0, head, sizeof(w0));
	w0 = (w0 & cpu_to_le32(~LNK_OWN)) | cpu_to_le32(LNK_TX_FIRST | LNK_TX_LAST);
	memcpy((u8 *)d + sizeof(w0), (const u8 *)head + sizeof(w0), head_len - sizeof(w0));
	d->buf_len = cpu_to_le16(len);
	d->buf = cpu_to_le32(frame);
	d->buf_hi = 0;
	d->next = next;
	d->next_hi = 0;
	d->unused[0] = d->unused[1] = 0;
	WRITE_ONCE(d->w[0], w0);
}

/* from now on the card may fetch it, whether it is told to look or still at work on the one before */
static void rtw88_lnk_tx_give(struct rtw88_lnk_tx *d)
{
	wmb();
	WRITE_ONCE(d->w[0], d->w[0] | cpu_to_le32(LNK_OWN));
	wmb();		/* before the register that says "look" */
}

/* Is the card done with this place? It clears the owner bit, and that is all it ever says. Is one such write lost, we'd wait at that place for
 * ever, and the card stops when it has gone round to the places behind it. But it finishes them one after the other: when the one behind is done
 * (read in this order), the card is past this one. It then has no owner and no length, which is a place without a frame */
static bool rtw88_lnk_done(__le32 *here, const __le32 *behind)
{
	const __le32 own = cpu_to_le32(LNK_OWN);

	if (!(READ_ONCE(*here) & own))
		return true;
	if (!behind || READ_ONCE(*behind) & own)
		return false;
	rmb();
	if (READ_ONCE(*here) & own)
		WRITE_ONCE(*here, 0);
	return true;
}

/* the first place the card has not finished: what a card with indexes would tell */
static u32 rtw88_lnk_tx_rp(struct rtw_pci_tx_ring *ring)
{
	u32 rp = READ_ONCE(ring->r.rp), wp = READ_ONCE(ring->r.wp);

	for (u32 n = 0; n < ring->r.len && rp != wp; n++) {
		u32 behind = (rp + 1) % ring->r.len;

		if (!rtw88_lnk_done(&rtw88_lnk_tx(ring, rp)->w[0], behind == wp ? NULL : &rtw88_lnk_tx(ring, behind)->w[0]))
			break;
		rp = behind;
	}
	rmb();
	return rp;
}

static void rtw88_lnk_rx_give(u8 *head, u32 idx, dma_addr_t skb_dma)
{
	struct rtw88_lnk_rx *d = (struct rtw88_lnk_rx *)(head + idx * LNK_RX_SIZE);
	u32 w0 = RTK_PCI_RX_BUF_SIZE & LNK_RX_LEN;

	if (idx == RTK_MAX_RX_DESC_NUM - 1)
		w0 |= LNK_RX_LAST_PLACE;
	WRITE_ONCE(d->w[0], cpu_to_le32(w0));
	memset(&d->w[1], 0, sizeof(d->w) - sizeof(d->w[0]));
	d->buf = cpu_to_le32(skb_dma + LNK_HEADROOM);
	d->buf_hi = 0;
	wmb();
	WRITE_ONCE(d->w[0], cpu_to_le32(w0 | LNK_OWN));
}

/* how many frames wait from the place we read next */
static int rtw88_lnk_rx_count(struct rtw_pci_rx_ring *ring)
{
	u32 i = ring->r.rp, n;

	for (n = 0; n < ring->r.len; n++) {
		u32 behind = (i + 1) % ring->r.len;

		/* (once round, the one behind the last is the first: it says nothing about the card) */
		if (!rtw88_lnk_done((__le32 *)(ring->r.head + i * LNK_RX_SIZE),
				    n + 1 == ring->r.len ? NULL : (__le32 *)(ring->r.head + behind * LNK_RX_SIZE)))
			break;
		i = behind;
	}
	rmb();
	return n;
}

/* the frame's description, put in front of it. Returns where it stands */
static u8 *rtw88_lnk_rx_status(struct rtw_pci_rx_ring *ring, u32 idx, struct sk_buff *skb)
{
	u8 *at = skb->data + LNK_HEADROOM - LNK_RX_STATUS;

	memcpy(at, ring->r.head + idx * LNK_RX_SIZE, LNK_RX_STATUS);
	return at;
}

/* all rings from their start, everything we had given is ours again. The card must not be using them */
static void rtw88_lnk_reset(struct rtw_dev *rtwdev, struct rtw_pci *rtwpci)
{
	struct rtw_pci_rx_ring *rx = &rtwpci->rx_rings[RTW_RX_QUEUE_MPDU];

	rtw_write8(rtwdev, LNK_DMA_STOP, 0xff);
	for (u8 q = 0; q < RTK_MAX_TX_QUEUE_NUM; q++) {
		rtw88_lnk_tx_empty(&rtwpci->tx_rings[q]);
		if (rtw88_lnk_q[q].desa)
			rtw_write32(rtwdev, rtw88_lnk_q[q].desa, rtwpci->tx_rings[q].r.dma);
	}
	for (u32 i = 0; i < rx->r.len; i++)
		rtw88_lnk_rx_give(rx->r.head, i, *(dma_addr_t *)rx->buf[i]->cb);
	rx->r.rp = 0;
	rx->r.wp = 0;
	rtw_write32(rtwdev, LNK_RX_DESA, rx->r.dma);
	rtw_write8_set(rtwdev, RTK_PCI_CTRL + 3, LNK_DMA_BURST);
	wmb();
}

/* what FreeBSD does at the end of the card's start and Linux's shared code for the USB and SDIO kinds doesn't */
static void rtw88_lnk_card_cfg(struct rtw_dev *rtwdev)
{
	rtw_write8_set(rtwdev, 0x0068, BIT(3));				/* multi function control */
	rtw_write8_set(rtwdev, REG_FWIMR + 3, BIT(6));
	rtw_write32(rtwdev, 0x0058, 0);					/* host system interrupts: nobody here reads them */
	rtw_write32(rtwdev, 0x005c, rtw_read32(rtwdev, 0x005c));
	rtw_write32(rtwdev, RTK_PCI_HISR0, 0xffffffff);
	rtw_write32(rtwdev, RTK_PCI_HISR1, 0xffffffff);
	rtw_write8_clr(rtwdev, 0x0286, BIT(2));				/* receive DMA goes */
	rtw_write8_clr(rtwdev, REG_SYS_CFG1, BIT(7));
}

#endif
