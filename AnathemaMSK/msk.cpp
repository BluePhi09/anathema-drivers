/*	$OpenBSD: if_msk.c,v 1.145 2024/08/31 16:23:09 deraadt Exp $	*/

/*
 * Copyright (c) 1997, 1998, 1999, 2000
 *	Bill Paul <wpaul@ctr.columbia.edu>.  All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. All advertising materials mentioning features or use of this software
 *    must display the following acknowledgement:
 *	This product includes software developed by Bill Paul.
 * 4. Neither the name of the author nor the names of any co-contributors
 *    may be used to endorse or promote products derived from this software
 *    without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY Bill Paul AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL Bill Paul OR THE VOICES IN HIS HEAD
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 * THE POSSIBILITY OF SUCH DAMAGE.
 *
 * $FreeBSD: /c/ncvs/src/sys/pci/if_sk.c,v 1.20 2000/04/22 02:16:37 wpaul Exp $
 */

/*
 * Copyright (c) 2003 Nathan L. Binkert <binkertn@umich.edu>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

/*
 * SysKonnect SK-NET gigabit ethernet driver for FreeBSD. Supports
 * the SK-984x series adapters, both single port and dual port.
 *
 * Written by Bill Paul <wpaul@ee.columbia.edu>
 * Department of Electrical Engineering
 * Columbia University, New York City
 */

/*
 * AnathemaMSK: OpenBSD's sys/dev/pci/if_msk.c at the revision above, the
 * Yukon-2 half of the sk/msk family, ported to macOS 27's kernel. The
 * hardware handling (chip identification, mskc_reset, msk_reset,
 * msk_init_yukon, msk_iff, msk_init, msk_stop, the status list in msk_intr,
 * msk_rxeof/msk_txeof, the list-element encapsulation, the GMAC SMI PHY
 * access and msk_miibus_statchg) follows if_msk.c function by function.
 * What changed:
 *  - mbufs and bus_dma maps: every ring slot owns a fixed 2 KB DMA buffer;
 *    frames are copied into it for transmit (AnathemaMSK.cpp, between
 *    msk_encap and msk_txstart) and out of it on receive (sk_input), so a
 *    frame is always one PACKET list element (plus ADDR64 when the high
 *    address changes, which it never does with buffers below 4 GiB);
 *  - mskc_attach/msk_attach keep the chip identification, reset, address
 *    and RAM buffer split; PCI mapping, interrupts and DMA allocation are
 *    AnathemaMSK.cpp's, and mii_attach is a probe of the 32 addresses for
 *    eephy(4) (eephy.cpp);
 *  - msk_intr is split in two: msk_intr_filter reads SK_Y2_ISSR2 (which
 *    masks the interrupt) in the primary interrupt filter, msk_intr does the
 *    rest on the IOKit work loop;
 *  - ifnet/ifqueue/if_rxr/timeout/kstat calls become fields and callbacks
 *    serviced by AnathemaMSK.cpp; locking is IOKit's work loop, so the spl
 *    calls and DMA syncs are gone (x86 DMA is coherent; barriers remain
 *    before the prefetch put index writes);
 *  - one port, no jumbo frames, no kstat MIB export.
 */

#include "msk_var.h"

#define MSK_STATUS_OWN_SHIFT		63
#define MSK_STATUS_OWN_MASK		0x1
#define MSK_STATUS_OPCODE_SHIFT		56
#define MSK_STATUS_OPCODE_MASK		0x7f

#define MSK_STATUS_OWN(_d) \
    (((_d) >> MSK_STATUS_OWN_SHIFT) & MSK_STATUS_OWN_MASK)
#define MSK_STATUS_OPCODE(_d) \
    (((_d) >> MSK_STATUS_OPCODE_SHIFT) & MSK_STATUS_OPCODE_MASK)

#define MSK_STATUS_OPCODE_RXSTAT	0x60
#define MSK_STATUS_OPCODE_RXTIMESTAMP	0x61
#define MSK_STATUS_OPCODE_RXVLAN	0x62
#define MSK_STATUS_OPCODE_RXCKSUM	0x64
#define MSK_STATUS_OPCODE_RXCKSUMVLAN	\
    (MSK_STATUS_OPCODE_RXVLAN | MSK_STATUS_OPCODE_RXCKSUM)
#define MSK_STATUS_OPCODE_RXTIMEVLAN	\
    (MSK_STATUS_OPCODE_RXVLAN | MSK_STATUS_OPCODE_RXTIMESTAMP)
#define MSK_STATUS_OPCODE_RSS_HASH	0x65
#define MSK_STATUS_OPCODE_TXIDX		0x68
#define MSK_STATUS_OPCODE_MACSEC	0x6c
#define MSK_STATUS_OPCODE_PUTIDX	0x70

#define MSK_STATUS_RXSTAT_PORT_SHIFT	48
#define MSK_STATUS_RXSTAT_PORT_MASK	0x1
#define MSK_STATUS_RXSTAT_LEN_SHIFT	32
#define MSK_STATUS_RXSTAT_LEN_MASK	0xffff
#define MSK_STATUS_RXSTAT_STATUS_SHIFT	0
#define MSK_STATUS_RXSTAT_STATUS_MASK	0xffffffff

#define MSK_STATUS_RXSTAT_PORT(_d) \
    (((_d) >> MSK_STATUS_RXSTAT_PORT_SHIFT) & MSK_STATUS_RXSTAT_PORT_MASK)
#define MSK_STATUS_RXSTAT_LEN(_d) \
    (((_d) >> MSK_STATUS_RXSTAT_LEN_SHIFT) & MSK_STATUS_RXSTAT_LEN_MASK)
#define MSK_STATUS_RXSTAT_STATUS(_d) \
    (((_d) >> MSK_STATUS_RXSTAT_STATUS_SHIFT) & MSK_STATUS_RXSTAT_STATUS_MASK)

#define MSK_STATUS_TXIDX_PORTA_SHIFT	0
#define MSK_STATUS_TXIDX_PORTA_MASK	0xfff
#define MSK_STATUS_TXIDX_PORTB_SHIFT	24
#define MSK_STATUS_TXIDX_PORTB_MASK	0xfff

#define MSK_STATUS_TXIDX_PORTA(_d) \
    (((_d) >> MSK_STATUS_TXIDX_PORTA_SHIFT) & MSK_STATUS_TXIDX_PORTA_MASK)
#define MSK_STATUS_TXIDX_PORTB(_d) \
    (((_d) >> MSK_STATUS_TXIDX_PORTB_SHIFT) & MSK_STATUS_TXIDX_PORTB_MASK)

#define printf(...)	IOLog(__VA_ARGS__)

static inline int msk_rxvalid(struct sk_softc *, u_int32_t, u_int32_t);
static void msk_rxeof(struct sk_if_softc *, uint16_t, uint32_t);
static void msk_txeof(struct sk_if_softc *, unsigned int);
static void msk_intr_yukon(struct sk_if_softc *);
static void msk_init_yukon(struct sk_if_softc *);
static int msk_newbuf(struct sk_if_softc *);
static int msk_init_rx_ring(struct sk_if_softc *);
static int msk_init_tx_ring(struct sk_if_softc *);
static void msk_fill_rx_ring(struct sk_if_softc *);

static inline u_int32_t
sk_win_read_4(struct sk_softc *sc, u_int32_t reg)
{
	return CSR_READ_4(sc, reg);
}

static inline u_int16_t
sk_win_read_2(struct sk_softc *sc, u_int32_t reg)
{
	return CSR_READ_2(sc, reg);
}

static inline u_int8_t
sk_win_read_1(struct sk_softc *sc, u_int32_t reg)
{
	return CSR_READ_1(sc, reg);
}

static inline void
sk_win_write_4(struct sk_softc *sc, u_int32_t reg, u_int32_t x)
{
	CSR_WRITE_4(sc, reg, x);
}

static inline void
sk_win_write_2(struct sk_softc *sc, u_int32_t reg, u_int16_t x)
{
	CSR_WRITE_2(sc, reg, x);
}

static inline void
sk_win_write_1(struct sk_softc *sc, u_int32_t reg, u_int8_t x)
{
	CSR_WRITE_1(sc, reg, x);
}

/*
 * A register that is read, changed and written back: one odd read must not
 * become the chip's setting. 0: no two reads agree.
 */
static int
sk_steady_4(struct sk_softc *sc, u_int32_t reg, u_int32_t *v)
{
	return (anaSteady((volatile uint32_t *)(sc->sk_bhandle + reg), v));
}

static int
sk_steady_1(struct sk_softc *sc, u_int32_t reg, u_int8_t *v)
{
	u_int8_t last = 0xff;
	int i;

	for (i = 0; i < 20; i++, last = *v)
		if ((*v = sk_win_read_1(sc, reg)) != 0xff && *v == last)
			return (1);
	return (0);
}

/* the MAC did not finish a PHY access: said once, and counted for the driver's timer */
static void
msk_phy_wait_failed(struct sk_if_softc *sc_if, const char *what)
{
	struct sk_softc *sc = sc_if->sk_softc;

	sc->sk_waitfails++;
	if (!anaInTime(&sc->sk_card) || sc->sk_waitsaid)
		return;
	sc->sk_waitsaid = true;
	printf("%s: phy %s\n", sc_if->sk_dvname, what);
}

int
msk_miibus_readreg(struct sk_if_softc *sc_if, int phy, int reg)
{
	struct AnaCard *card = &sc_if->sk_softc->sk_card;
	u_int16_t val = 0;
	int i;

	if (!anaInTime(card)) {
		sc_if->sk_softc->sk_waitfails++;
		return (0);
	}

	SK_YU_WRITE_2(sc_if, YUKON_SMICR, YU_SMICR_PHYAD(phy) |
		      YU_SMICR_REGAD(reg) | YU_SMICR_OP_READ);

	for (i = 0; i < SK_TIMEOUT && anaInTime(card); i++) {
		anaWait(card, 1);
		val = SK_YU_READ_2(sc_if, YUKON_SMICR);
		if (val != 0xffff && (val & YU_SMICR_READ_VALID))
			break;
	}

	if (i == SK_TIMEOUT || !anaInTime(card)) {
		msk_phy_wait_failed(sc_if, "failed to come ready");
		return (0);
	}

	/* an absent PHY reads all ones each time, an odd read does not */
	for (i = 0; i < 3; i++)
		if ((val = SK_YU_READ_2(sc_if, YUKON_SMIDR)) != 0xffff)
			break;
	sc_if->sk_softc->sk_waitfails = 0;

	return (val);
}

void
msk_miibus_writereg(struct sk_if_softc *sc_if, int phy, int reg, int val)
{
	struct AnaCard *card = &sc_if->sk_softc->sk_card;
	int i;

	if (!anaInTime(card)) {
		sc_if->sk_softc->sk_waitfails++;
		return;
	}

	SK_YU_WRITE_2(sc_if, YUKON_SMIDR, val);
	SK_YU_WRITE_2(sc_if, YUKON_SMICR, YU_SMICR_PHYAD(phy) |
		      YU_SMICR_REGAD(reg) | YU_SMICR_OP_WRITE);

	for (i = 0; i < SK_TIMEOUT && anaInTime(card); i++) {
		anaWait(card, 1);
		if (!(SK_YU_READ_2(sc_if, YUKON_SMICR) & YU_SMICR_BUSY))
			break;
	}

	if (i == SK_TIMEOUT || !anaInTime(card))
		msk_phy_wait_failed(sc_if, "write timed out");
	else
		sc_if->sk_softc->sk_waitfails = 0;
}

void
msk_miibus_statchg(struct sk_if_softc *sc_if)
{
	struct msk_mii *mii = &sc_if->sk_mii;
	int gpcr;

	/* OpenBSD reads both bits back; msk_init_yukon sets both, always, and an odd read would switch them off */
	gpcr = YU_GPCR_TXEN | YU_GPCR_RXEN;

	if (mii->mii_media_sel != MSK_MEDIA_AUTO ||
	    sc_if->sk_softc->sk_type == SK_YUKON_FE_P) {
		/* Set speed. */
		gpcr |= YU_GPCR_SPEED_DIS;
		switch (mii->mii_media_active) {
		case MSK_MEDIA_1000:
			gpcr |= (YU_GPCR_GIG | YU_GPCR_SPEED);
			break;
		case MSK_MEDIA_100:
			gpcr |= YU_GPCR_SPEED;
			break;
		default:
			break;
		}

		/* Set duplex. */
		gpcr |= YU_GPCR_DPLX_DIS;
		if (mii->mii_fdx)
			gpcr |= YU_GPCR_DUPLEX;

		/* Disable flow control. */
		gpcr |= YU_GPCR_FCTL_DIS;
		gpcr |= (YU_GPCR_FCTL_TX_DIS | YU_GPCR_FCTL_RX_DIS);
	}

	SK_YU_WRITE_2(sc_if, YUKON_GPCR, gpcr);
}

/* big-endian CRC-32 of a MAC address (ether_crc32_be in OpenBSD's net/if_ethersubr.c) */
static u_int32_t
ether_crc32_be(const u_int8_t *buf, size_t len)
{
	u_int32_t c, crc, carry;
	size_t i, j;

	crc = 0xffffffffU;	/* initial value */

	for (i = 0; i < len; i++) {
		c = buf[i];
		for (j = 0; j < 8; j++) {
			carry = ((crc & 0x80000000U) ? 1 : 0) ^ (c & 0x01);
			crc <<= 1;
			c >>= 1;
			if (carry)
				crc = (crc ^ 0x04c11db6) | carry;
		}
	}

	return (crc);
}

void
msk_iff(struct sk_if_softc *sc_if)
{
	u_int32_t hashes[2];
	u_int16_t rcr;
	int h, i;

	/* what msk_init_yukon sets; not read back, for an odd read's sake */
	rcr = YU_RCR_CRCR;

	/*
	 * Always accept frames destined to our station address.
	 */
	rcr |= YU_RCR_UFLEN;

	if (sc_if->if_flags & (IFF_PROMISC | IFF_ALLMULTI)) {
		if (sc_if->if_flags & IFF_PROMISC)
			rcr &= ~YU_RCR_UFLEN;
		else
			rcr |= YU_RCR_MUFLEN;
		hashes[0] = hashes[1] = 0xFFFFFFFF;
	} else {
		rcr |= YU_RCR_MUFLEN;
		/* Program new filter. */
		hashes[0] = hashes[1] = 0;

		for (i = 0; i < sc_if->sk_mcast_cnt; i++) {
			h = ether_crc32_be(sc_if->sk_mcast[i],
			    ETHER_ADDR_LEN) & ((1 << SK_HASH_BITS) - 1);

			if (h < 32)
				hashes[0] |= (1 << h);
			else
				hashes[1] |= (1 << (h - 32));
		}
	}

	SK_YU_WRITE_2(sc_if, YUKON_MCAH1, hashes[0] & 0xffff);
	SK_YU_WRITE_2(sc_if, YUKON_MCAH2, (hashes[0] >> 16) & 0xffff);
	SK_YU_WRITE_2(sc_if, YUKON_MCAH3, hashes[1] & 0xffff);
	SK_YU_WRITE_2(sc_if, YUKON_MCAH4, (hashes[1] >> 16) & 0xffff);
	SK_YU_WRITE_2(sc_if, YUKON_RCR, rcr);
}

static int
msk_init_rx_ring(struct sk_if_softc *sc_if)
{
	struct msk_ring_data	*rd = sc_if->sk_rdata;
	struct msk_rx_desc	*r;

	memset(rd->sk_rx_ring, 0, sizeof(struct msk_rx_desc) * MSK_RX_RING_CNT);
	memset(sc_if->sk_cdata.sk_rx_busy, 0, sizeof(sc_if->sk_cdata.sk_rx_busy));

	r = &rd->sk_rx_ring[0];
	r->sk_addr = htole32(0);
	r->sk_opcode = SK_Y2_RXOPC_OWN | SK_Y2_RXOPC_ADDR64;

	sc_if->sk_cdata.sk_rx_prod = 1;
	sc_if->sk_cdata.sk_rx_cons = 0;
	sc_if->sk_cdata.sk_rx_hiaddr = 0;

	/*
	 * up to two ring entries per packet, so the effective ring size is
	 * halved
	 */
	sc_if->sk_cdata.sk_rx_inuse = 0;

	msk_fill_rx_ring(sc_if);
	return (0);
}

static int
msk_init_tx_ring(struct sk_if_softc *sc_if)
{
	struct msk_ring_data	*rd = sc_if->sk_rdata;
	struct msk_tx_desc	*t;

	memset(rd->sk_tx_ring, 0, sizeof(struct msk_tx_desc) * MSK_TX_RING_CNT);
	memset(sc_if->sk_cdata.sk_tx_busy, 0, sizeof(sc_if->sk_cdata.sk_tx_busy));

	t = &rd->sk_tx_ring[0];
	t->sk_addr = htole32(0);
	t->sk_opcode = SK_Y2_TXOPC_OWN | SK_Y2_TXOPC_ADDR64;

	sc_if->sk_cdata.sk_tx_prod = 1;
	sc_if->sk_cdata.sk_tx_cons = 0;
	sc_if->sk_cdata.sk_tx_hiaddr = 0;

	return (0);
}

/* post the buffer of ring slot prod (msk_newbuf without the mbuf) */
/*
 * A receive report does not say which buffer it is about, just "the next one".
 * One report too few or too many, and every frame after it is taken from its
 * neighbour's buffer. So a buffer goes out with a mark no frame begins with
 * (its sender would be a group address): still there when the frame should
 * be, or gone without a report, tells that the two lost count.
 */
#define MSK_BUF_MARK	0xfffefdfcfbfaf9f8ULL

static volatile uint64_t *
msk_rx_mark(struct sk_if_softc *sc_if, int slot)
{
	return ((volatile uint64_t *)
	    (sc_if->sk_rx_buf + (size_t)slot * MSK_BUF_SIZE));
}

static int
msk_newbuf(struct sk_if_softc *sc_if)
{
	struct msk_ring_data	*rd = sc_if->sk_rdata;
	struct msk_rx_desc	*r;
	uint64_t		addr;
	uint32_t		prod;
	uint32_t		hiaddr;

	prod = sc_if->sk_cdata.sk_rx_prod;

	/* high 32 bits of address */
	addr = sc_if->sk_rx_buf_pa + (uint64_t)prod * MSK_BUF_SIZE;
	hiaddr = addr >> 32;
	if (sc_if->sk_cdata.sk_rx_hiaddr != hiaddr) {
		r = &rd->sk_rx_ring[prod];
		r->sk_addr = htole32(hiaddr);
		r->sk_len = htole16(0);
		r->sk_ctl = 0;
		r->sk_opcode = SK_Y2_RXOPC_OWN | SK_Y2_RXOPC_ADDR64;

		sc_if->sk_cdata.sk_rx_hiaddr = hiaddr;

		SK_INC(prod, MSK_RX_RING_CNT);
		addr = sc_if->sk_rx_buf_pa + (uint64_t)prod * MSK_BUF_SIZE;
	}

	r = &rd->sk_rx_ring[prod];
	r->sk_addr = htole32((uint32_t)addr);
	r->sk_len = htole16(sc_if->sk_pktlen);
	r->sk_ctl = 0;
	r->sk_opcode = SK_Y2_RXOPC_OWN | SK_Y2_RXOPC_PACKET;

	*msk_rx_mark(sc_if, prod) = MSK_BUF_MARK;
	sc_if->sk_cdata.sk_rx_busy[prod] = 1;

	SK_INC(prod, MSK_RX_RING_CNT);
	sc_if->sk_cdata.sk_rx_prod = prod;

	return (1);
}

/*
 * Does the chip take what is written? Asked with the interrupt mask, two bits
 * of units that are off, while everything is stopped. What was written before
 * has arrived too then: PCI keeps the order.
 */
int
msk_takes_writes(struct sk_softc *sc)
{
	const u_int32_t quiet = SK_Y2_IMR_TIMER | SK_Y2_IMR_SW;
	int takes;

	CSR_WRITE_4(sc, SK_IMR, quiet);
	takes = CSR_READ_4(sc, SK_IMR) == quiet;
	CSR_WRITE_4(sc, SK_IMR, 0);
	return (takes && CSR_READ_4(sc, SK_IMR) == 0);
}

/*
 * Force the GEnesis into reset, then bring it out of reset. 0: it does not
 * give sensible answers.
 */
int
mskc_reset(struct sk_softc *sc)
{
	u_int32_t imtimer_ticks, reg1;
	int reg;
	unsigned int i;

	CSR_WRITE_1(sc, SK_CSR, SK_CSR_SW_RESET);
	CSR_WRITE_1(sc, SK_CSR, SK_CSR_MASTER_RESET);

	anaWait(&sc->sk_card, 1000);
	CSR_WRITE_1(sc, SK_CSR, SK_CSR_SW_UNRESET);
	anaWait(&sc->sk_card, 2);
	CSR_WRITE_1(sc, SK_CSR, SK_CSR_MASTER_UNRESET);

	sk_win_write_1(sc, SK_TESTCTL1, 2);

	if (sc->sk_type == SK_YUKON_EC_U || sc->sk_type == SK_YUKON_EX ||
	    sc->sk_type >= SK_YUKON_FE_P) {
		/* enable all clocks. */
		sk_win_write_4(sc, SK_Y2_PCI_REG(SK_PCI_OURREG3), 0);
		if (!sk_steady_4(sc, SK_Y2_PCI_REG(SK_PCI_OURREG4), &reg1))
			return (0);
		reg1 &= (SK_Y2_REG4_FORCE_ASPM_REQUEST|
		    SK_Y2_REG4_ASPM_GPHY_LINK_DOWN|
		    SK_Y2_REG4_ASPM_INT_FIFO_EMPTY|
		    SK_Y2_REG4_ASPM_CLKRUN_REQUEST);
		sk_win_write_4(sc, SK_Y2_PCI_REG(SK_PCI_OURREG4), reg1);

		if (!sk_steady_4(sc, SK_Y2_PCI_REG(SK_PCI_OURREG5), &reg1))
			return (0);
		reg1 &= SK_Y2_REG5_TIM_VMAIN_AV_MASK;
		sk_win_write_4(sc, SK_Y2_PCI_REG(SK_PCI_OURREG5), reg1);
		sk_win_write_4(sc, SK_Y2_PCI_REG(SK_PCI_CFGREG1), 0);

		/*
		 * Disable status race, workaround for Yukon EC Ultra &
		 * Yukon EX.
		 */
		if (!sk_steady_4(sc, SK_GPIO, &reg1))
			return (0);
		reg1 |= SK_Y2_GPIO_STAT_RACE_DIS;
		sk_win_write_4(sc, SK_GPIO, reg1);
		sk_win_read_4(sc, SK_GPIO);
	}

	if (!sk_steady_4(sc, SK_Y2_PCI_REG(SK_PCI_OURREG1), &reg1))
		return (0);
	if (sc->sk_type == SK_YUKON_XL && sc->sk_rev > SK_YUKON_XL_REV_A1)
		reg1 |= (SK_Y2_REG1_PHY1_COMA | SK_Y2_REG1_PHY2_COMA);
	else
		reg1 &= ~(SK_Y2_REG1_PHY1_COMA | SK_Y2_REG1_PHY2_COMA);
	sk_win_write_4(sc, SK_Y2_PCI_REG(SK_PCI_OURREG1), reg1);

	if (sc->sk_type == SK_YUKON_XL && sc->sk_rev > SK_YUKON_XL_REV_A1)
		sk_win_write_1(sc, SK_Y2_CLKGATE,
		    SK_Y2_CLKGATE_LINK1_GATE_DIS |
		    SK_Y2_CLKGATE_LINK2_GATE_DIS |
		    SK_Y2_CLKGATE_LINK1_CORE_DIS |
		    SK_Y2_CLKGATE_LINK2_CORE_DIS |
		    SK_Y2_CLKGATE_LINK1_PCI_DIS | SK_Y2_CLKGATE_LINK2_PCI_DIS);
	else
		sk_win_write_1(sc, SK_Y2_CLKGATE, 0);

	CSR_WRITE_2(sc, SK_LINK_CTRL, SK_LINK_RESET_SET);
	CSR_WRITE_2(sc, SK_LINK_CTRL + SK_WIN_LEN, SK_LINK_RESET_SET);
	anaWait(&sc->sk_card, 1000);
	CSR_WRITE_2(sc, SK_LINK_CTRL, SK_LINK_RESET_CLEAR);
	CSR_WRITE_2(sc, SK_LINK_CTRL + SK_WIN_LEN, SK_LINK_RESET_CLEAR);

	if (sc->sk_type == SK_YUKON_EX || sc->sk_type == SK_YUKON_SUPR) {
		CSR_WRITE_2(sc, SK_GMAC_CTRL, SK_GMAC_BYP_MACSECRX |
		    SK_GMAC_BYP_MACSECTX | SK_GMAC_BYP_RETR_FIFO);
	}

	sk_win_write_1(sc, SK_TESTCTL1, 1);

	/* Disable ASF */
	CSR_WRITE_1(sc, SK_Y2_ASF_CSR, SK_Y2_ASF_RESET);
	CSR_WRITE_2(sc, SK_CSR, SK_CSR_ASF_OFF);

	/* Clear I2C IRQ noise */
	CSR_WRITE_4(sc, SK_I2CHWIRQ, 1);

	/* Disable hardware timer */
	CSR_WRITE_1(sc, SK_TIMERCTL, SK_IMCTL_STOP);
	CSR_WRITE_1(sc, SK_TIMERCTL, SK_IMCTL_IRQ_CLEAR);

	/* Disable descriptor polling */
	CSR_WRITE_4(sc, SK_DPT_TIMER_CTRL, SK_DPT_TCTL_STOP);

	/* Disable time stamps */
	CSR_WRITE_1(sc, SK_TSTAMP_CTL, SK_TSTAMP_STOP);
	CSR_WRITE_1(sc, SK_TSTAMP_CTL, SK_TSTAMP_IRQ_CLEAR);

	/* Enable RAM interface */
	sk_win_write_1(sc, SK_RAMCTL, SK_RAMCTL_UNRESET);
	for (reg = SK_TO0;reg <= SK_TO11; reg++)
		sk_win_write_1(sc, reg, 36);
	sk_win_write_1(sc, SK_RAMCTL + (SK_WIN_LEN / 2), SK_RAMCTL_UNRESET);
	for (reg = SK_TO0;reg <= SK_TO11; reg++)
		sk_win_write_1(sc, reg + (SK_WIN_LEN / 2), 36);

	/*
	 * Configure interrupt moderation. The moderation timer
	 * defers interrupts specified in the interrupt moderation
	 * timer mask based on the timeout specified in the interrupt
	 * moderation timer init register. Each bit in the timer
	 * register represents one tick, so to specify a timeout in
	 * microseconds, we have to multiply by the correct number of
	 * ticks-per-microsecond.
	 */
	switch (sc->sk_type) {
	case SK_YUKON_EC:
	case SK_YUKON_EC_U:
	case SK_YUKON_EX:
	case SK_YUKON_SUPR:
	case SK_YUKON_ULTRA2:
	case SK_YUKON_OPTIMA:
	case SK_YUKON_PRM:
	case SK_YUKON_OPTIMA2:
		imtimer_ticks = SK_IMTIMER_TICKS_YUKON_EC;
		break;
	case SK_YUKON_FE:
		imtimer_ticks = SK_IMTIMER_TICKS_YUKON_FE;
		break;
	case SK_YUKON_FE_P:
		imtimer_ticks = SK_IMTIMER_TICKS_YUKON_FE_P;
		break;
	case SK_YUKON_XL:
		imtimer_ticks = SK_IMTIMER_TICKS_YUKON_XL;
		break;
	default:
		imtimer_ticks = SK_IMTIMER_TICKS_YUKON;
		break;
	}

	/* Reset status ring. */
	for (i = 0; i < MSK_STATUS_RING_CNT; i++)
		sc->sk_status_ring[i] = htole64(0);
	sc->sk_status_idx = 0;

	sk_win_write_4(sc, SK_STAT_BMU_CSR, SK_STAT_BMU_RESET);
	sk_win_write_4(sc, SK_STAT_BMU_CSR, SK_STAT_BMU_UNRESET);

	sk_win_write_2(sc, SK_STAT_BMU_LIDX, MSK_STATUS_RING_CNT - 1);
	sk_win_write_4(sc, SK_STAT_BMU_ADDRLO, (uint32_t)sc->sk_status_pa);
	sk_win_write_4(sc, SK_STAT_BMU_ADDRHI, (u_int64_t)sc->sk_status_pa >> 32);
	sk_win_write_2(sc, SK_STAT_BMU_TX_THRESH, 10);
	sk_win_write_1(sc, SK_STAT_BMU_FIFOWM, 16);
	sk_win_write_1(sc, SK_STAT_BMU_FIFOIWM, 16);

	sk_win_write_4(sc, SK_Y2_ISR_ITIMERINIT, SK_IM_USECS(4));

	sk_win_write_4(sc, SK_STAT_BMU_CSR, SK_STAT_BMU_ON);

	sk_win_write_1(sc, SK_Y2_LEV_ITIMERCTL, SK_IMCTL_START);
	sk_win_write_1(sc, SK_Y2_TX_ITIMERCTL, SK_IMCTL_START);
	sk_win_write_1(sc, SK_Y2_ISR_ITIMERCTL, SK_IMCTL_START);
	return (anaInTime(&sc->sk_card));
}

void
msk_reset(struct sk_if_softc *sc_if)
{
	/* GMAC and GPHY Reset */
	SK_IF_WRITE_4(sc_if, 0, SK_GMAC_CTRL, SK_GMAC_RESET_SET);
	SK_IF_WRITE_4(sc_if, 0, SK_GPHY_CTRL, SK_GPHY_RESET_SET);
	anaWait(&sc_if->sk_softc->sk_card, 1000);
	SK_IF_WRITE_4(sc_if, 0, SK_GPHY_CTRL, SK_GPHY_RESET_CLEAR);
	SK_IF_WRITE_4(sc_if, 0, SK_GMAC_CTRL, SK_GMAC_LOOP_OFF |
		      SK_GMAC_PAUSE_ON | SK_GMAC_RESET_CLEAR);
}

/*
 * Each XMAC chip is attached as a separate logical IP interface.
 * Single port cards will have only one logical interface of course.
 * (mskc_attach has run; the rings and buffers are set up by the caller.)
 */
int
msk_attach(struct sk_softc *sc, struct sk_if_softc *sc_if)
{
	u_int32_t lo, hi;
	int i;
	u_int32_t chunk;

	sc_if->sk_port = SK_PORT_A;
	sc_if->sk_softc = sc;
	sc->sk_if[SK_PORT_A] = sc_if;

	/*
	 * Get station address for this interface. Note that
	 * dual port cards actually come with three station
	 * addresses: one for each port, plus an extra. The
	 * extra one is used by the SysKonnect driver software
	 * as a 'virtual' station address for when both ports
	 * are operating in failover mode. Currently we don't
	 * use this extra address.
	 */
	if (!sk_steady_4(sc, SK_MAC0_0 + sc_if->sk_port * 8, &lo) ||
	    !sk_steady_4(sc, SK_MAC0_0 + sc_if->sk_port * 8 + 4, &hi))
		return (0);
	for (i = 0; i < ETHER_ADDR_LEN; i++)
		sc_if->sk_enaddr[i] = i < 4 ? lo >> i * 8 : hi >> (i - 4) * 8;
	if ((sc_if->sk_enaddr[0] & 1) != 0 || (lo | (hi & 0xffff)) == 0) {
		printf("%s: no usable station address\n", sc_if->sk_dvname);
		return (0);
	}

	/*
	 * Set up RAM buffer addresses. The Yukon2 has a small amount
	 * of SRAM on it, somewhere between 4K and 48K.  We need to
	 * divide this up between the transmitter and receiver.  We
	 * give the receiver 2/3 of the memory (rounded down), and the
	 * transmitter whatever remains.
	 */
	chunk = (2 * (sc->sk_ramsize / sizeof(u_int64_t)) / 3) & ~0xff;
	sc_if->sk_rx_ramstart = 0;
	sc_if->sk_rx_ramend = sc_if->sk_rx_ramstart + chunk - 1;
	chunk = (sc->sk_ramsize / sizeof(u_int64_t)) - chunk;
	sc_if->sk_tx_ramstart = sc_if->sk_rx_ramend + 1;
	sc_if->sk_tx_ramend = sc_if->sk_tx_ramstart + chunk - 1;

	/* msk(4) uses jumbo buffers; AnathemaMSK copies through 2 KB slots */
	sc_if->sk_pktlen = MSK_BUF_SIZE - 8;

	msk_reset(sc_if);

	/*
	 * Do miibus setup.
	 */
	msk_init_yukon(sc_if);

	sc_if->sk_mii.mii_flags = MIIF_DOPAUSE;
	if (sc->sk_fibertype)
		sc_if->sk_mii.mii_flags |= MIIF_HAVEFIBER;
	sc_if->sk_mii.mii_media_sel = MSK_MEDIA_AUTO;
	if (eephy_attach(sc_if) != 0)
		printf("%s: no PHY found!\n", sc_if->sk_dvname);
	return (anaInTime(&sc->sk_card));
}

/*
 * Attach the controller: identify the chip and reset it (mskc_attach after
 * the PCI mapping, interrupt and status list allocation).
 */
int
mskc_attach(struct sk_softc *sc)
{
	u_int8_t hw, pmd, rev, ram;
	const char *revstr = NULL;

	if (!sk_steady_1(sc, SK_CHIPVER, &sc->sk_type) ||
	    !sk_steady_1(sc, SK_CONFIG, &rev)) {
		printf("%s: the chip does not answer\n", sc->sk_dvname);
		return (ENXIO);
	}
	sc->sk_rev = rev >> 4;

	/* bail out here if chip is not recognized */
	if (!(SK_IS_YUKON2(sc))) {
		printf("%s: unknown chip type: %d\n", sc->sk_dvname, sc->sk_type);
		return (ENXIO);
	}

	/* Reset the adapter. */
	if (!msk_takes_writes(sc) || !mskc_reset(sc) ||
	    !sk_steady_1(sc, SK_EPROM0, &ram)) {
		printf("%s: the chip cannot be reset\n", sc->sk_dvname);
		return (ENXIO);
	}

	sc->sk_ramsize = ram * 4096;

	if (sk_steady_1(sc, SK_PMDTYPE, &pmd) == 0)
		pmd = 0;
	if (pmd == 'L' || pmd == 'S' || pmd == 'P')
		sc->sk_fibertype = 1;

	switch (sc->sk_type) {
	case SK_YUKON_XL:
		sc->sk_name = "Yukon-2 XL";
		break;
	case SK_YUKON_EC_U:
		sc->sk_name = "Yukon-2 EC Ultra";
		break;
	case SK_YUKON_EX:
		sc->sk_name = "Yukon-2 Extreme";
		break;
	case SK_YUKON_EC:
		sc->sk_name = "Yukon-2 EC";
		break;
	case SK_YUKON_FE:
		sc->sk_name = "Yukon-2 FE";
		break;
	case SK_YUKON_FE_P:
		sc->sk_name = "Yukon-2 FE+";
		break;
	case SK_YUKON_SUPR:
		sc->sk_name = "Yukon-2 Supreme";
		break;
	case SK_YUKON_ULTRA2:
		sc->sk_name = "Yukon-2 Ultra 2";
		break;
	case SK_YUKON_OPTIMA:
		sc->sk_name = "Yukon-2 Optima";
		break;
	case SK_YUKON_PRM:
		sc->sk_name = "Yukon-2 Optima Prime";
		break;
	case SK_YUKON_OPTIMA2:
		sc->sk_name = "Yukon-2 Optima 2";
		break;
	default:
		sc->sk_name = "Yukon (Unknown)";
	}

	if (sc->sk_type == SK_YUKON_XL) {
		switch (sc->sk_rev) {
		case SK_YUKON_XL_REV_A0:
			revstr = "A0";
			break;
		case SK_YUKON_XL_REV_A1:
			revstr = "A1";
			break;
		case SK_YUKON_XL_REV_A2:
			revstr = "A2";
			break;
		case SK_YUKON_XL_REV_A3:
			revstr = "A3";
			break;
		default:
			;
		}
	}

	if (sc->sk_type == SK_YUKON_EC) {
		switch (sc->sk_rev) {
		case SK_YUKON_EC_REV_A1:
			revstr = "A1";
			break;
		case SK_YUKON_EC_REV_A2:
			revstr = "A2";
			break;
		case SK_YUKON_EC_REV_A3:
			revstr = "A3";
			break;
		default:
			;
		}
	}

	if (sc->sk_type == SK_YUKON_EC_U) {
		switch (sc->sk_rev) {
		case SK_YUKON_EC_U_REV_A0:
			revstr = "A0";
			break;
		case SK_YUKON_EC_U_REV_A1:
			revstr = "A1";
			break;
		case SK_YUKON_EC_U_REV_B0:
			revstr = "B0";
			break;
		case SK_YUKON_EC_U_REV_B1:
			revstr = "B1";
			break;
		default:
			;
		}
	}

	if (sc->sk_type == SK_YUKON_FE) {
		switch (sc->sk_rev) {
		case SK_YUKON_FE_REV_A1:
			revstr = "A1";
			break;
		case SK_YUKON_FE_REV_A2:
			revstr = "A2";
			break;
		default:
			;
		}
	}

	if (sc->sk_type == SK_YUKON_FE_P && sc->sk_rev == SK_YUKON_FE_P_REV_A0)
		revstr = "A0";

	if (sc->sk_type == SK_YUKON_EX) {
		switch (sc->sk_rev) {
		case SK_YUKON_EX_REV_A0:
			revstr = "A0";
			break;
		case SK_YUKON_EX_REV_B0:
			revstr = "B0";
			break;
		default:
			;
		}
	}

	if (sc->sk_type == SK_YUKON_SUPR) {
		switch (sc->sk_rev) {
		case SK_YUKON_SUPR_REV_A0:
			revstr = "A0";
			break;
		case SK_YUKON_SUPR_REV_B0:
			revstr = "B0";
			break;
		case SK_YUKON_SUPR_REV_B1:
			revstr = "B1";
			break;
		default:
			;
		}
	}

	if (sc->sk_type == SK_YUKON_PRM) {
		switch (sc->sk_rev) {
		case SK_YUKON_PRM_REV_Z1:
			revstr = "Z1";
			break;
		case SK_YUKON_PRM_REV_A0:
			revstr = "A0";
			break;
		default:
			;
		}
	}
	sc->sk_revstr = revstr;

	sc->sk_macs = 1;

	hw = sk_win_read_1(sc, SK_Y2_HWRES);
	if ((hw & SK_Y2_HWRES_LINK_MASK) == SK_Y2_HWRES_LINK_DUAL) {
		if ((sk_win_read_1(sc, SK_Y2_CLKGATE) &
		    SK_Y2_CLKGATE_LINK2_INACTIVE) == 0)
			sc->sk_macs++;
	}

	return (0);
}

/* the LED once the interface is attached (end of mskc_attach) */
void
msk_led_on(struct sk_softc *sc)
{
	/* Turn on the 'driver is loaded' LED. */
	CSR_WRITE_2(sc, SK_LED, SK_LED_GREEN_ON);
}

unsigned int
msk_tx_free(struct sk_if_softc *sc_if)
{
	uint32_t prod, free;

	prod = sc_if->sk_cdata.sk_tx_prod;
	free = sc_if->sk_cdata.sk_tx_cons;
	if (free <= prod)
		free += MSK_TX_RING_CNT;
	free -= prod;
	return (free);
}

/*
 * msk_encap for one frame of len bytes: returns the number of list elements
 * used and, in *slot, the ring slot whose buffer must hold the frame. The
 * caller copies the frame there and calls msk_txstart (msk_start's tail).
 */
unsigned int
msk_encap(struct sk_if_softc *sc_if, uint32_t prod, unsigned int len,
    unsigned int *slot)
{
	struct msk_ring_data	*rd = sc_if->sk_rdata;
	struct msk_tx_desc	*t;
	uint64_t		addr;
	uint32_t		hiaddr;
	uint32_t		next;
	unsigned int		entries = 0;

	next = prod;
	addr = sc_if->sk_tx_buf_pa + (uint64_t)next * MSK_BUF_SIZE;
	/* high 32 bits of address */
	hiaddr = addr >> 32;
	if (sc_if->sk_cdata.sk_tx_hiaddr != hiaddr) {
		t = &rd->sk_tx_ring[next];
		t->sk_addr = htole32(hiaddr);
		t->sk_opcode = SK_Y2_TXOPC_OWN | SK_Y2_TXOPC_ADDR64;

		sc_if->sk_cdata.sk_tx_hiaddr = hiaddr;

		SK_INC(next, MSK_TX_RING_CNT);
		entries++;
		addr = sc_if->sk_tx_buf_pa + (uint64_t)next * MSK_BUF_SIZE;
		if ((addr >> 32) != hiaddr)
			sc_if->sk_cdata.sk_tx_hiaddr = ~0U;	/* retry next time */
	}

	/* low 32 bits of address + length */
	t = &rd->sk_tx_ring[next];
	t->sk_addr = htole32((uint32_t)addr);
	t->sk_len = htole16(len);
	t->sk_ctl = SK_Y2_TXCTL_LASTFRAG;
	t->sk_opcode = SK_Y2_TXOPC_OWN | SK_Y2_TXOPC_PACKET;
	entries++;

	sc_if->sk_cdata.sk_tx_busy[next] = 1;
	*slot = next;

	return (entries);
}

/* the end of msk_start: hand the new list elements to the chip */
void
msk_txstart(struct sk_if_softc *sc_if, uint32_t prod)
{
	/* the list elements and the frame must be in memory before the put */
	__sync_synchronize();

	/* Transmit */
	sc_if->sk_cdata.sk_tx_prod = prod;
	SK_IF_WRITE_2(sc_if, 1, SK_TXQA1_Y2_PREF_PUTIDX, prod);
}

static inline int
msk_rxvalid(struct sk_softc *sc, u_int32_t stat, u_int32_t len)
{
	if ((stat & (YU_RXSTAT_CRCERR | YU_RXSTAT_LONGERR |
	    YU_RXSTAT_MIIERR | YU_RXSTAT_BADFC | YU_RXSTAT_GOODFC |
	    YU_RXSTAT_JABBER)) != 0 ||
	    (stat & YU_RXSTAT_RXOK) != YU_RXSTAT_RXOK ||
	    YU_RXSTAT_BYTES(stat) != len)
		return (0);

	return (1);
}

static void
msk_rxeof(struct sk_if_softc *sc_if, uint16_t len, uint32_t rxstat)
{
	struct sk_softc		*sc = sc_if->sk_softc;
	int			prod, cons, tail = 0;
	int			found = 0;

	prod = sc_if->sk_cdata.sk_rx_prod;
	cons = sc_if->sk_cdata.sk_rx_cons;

	while (cons != prod) {
		tail = cons;
	  	SK_INC(cons, MSK_RX_RING_CNT);

		if (sc_if->sk_cdata.sk_rx_busy[tail]) {
			/* found it */
			found = 1;
			break;
		}
	}
	sc_if->sk_cdata.sk_rx_cons = cons;

	if (!found) {
		/* a frame, and the chip had no buffer: one of the two is wrong, and so is every buffer after it */
		sc->sk_wrong++;
		return;
	}

	sc_if->sk_cdata.sk_rx_busy[tail] = 0;
	sc_if->sk_cdata.sk_rx_inuse--;

	if (*msk_rx_mark(sc_if, tail) == MSK_BUF_MARK) {
		sc->sk_wrong++;
		return;
	}

	if (len < SK_MIN_FRAMELEN || len > MSK_MAX_FRAME ||
	    len > sc_if->sk_pktlen || msk_rxvalid(sc, rxstat, len) == 0) {
		if (sc_if->sk_ierror)
			sc_if->sk_ierror(sc_if->sk_ctx);
		return;
	}

	sc_if->sk_input(sc_if->sk_ctx,
	    sc_if->sk_rx_buf + (size_t)tail * MSK_BUF_SIZE, len);
	sc_if->sk_rx_count++;
}

static void
msk_txeof(struct sk_if_softc *sc_if, unsigned int prod)
{
	uint32_t		cons;

	/*
	 * Go through our tx ring and free mbufs for those
	 * frames that have been sent.
	 */
	cons = sc_if->sk_cdata.sk_tx_cons;

	if (cons == prod)
		return;
	/* outside the ring (the field has 12 bits), or past what was queued: not true; the loop would never end or give
	 * back slots still in use. */
	if (prod >= MSK_TX_RING_CNT || (prod + MSK_TX_RING_CNT - cons) % MSK_TX_RING_CNT >
	    (sc_if->sk_cdata.sk_tx_prod + MSK_TX_RING_CNT - cons) % MSK_TX_RING_CNT) {
		sc_if->sk_softc->sk_wrong++;
		return;
	}

	while (cons != prod) {
		sc_if->sk_cdata.sk_tx_busy[cons] = 0;
		SK_INC(cons, MSK_TX_RING_CNT);
	}
	sc_if->sk_cdata.sk_tx_cons = cons;

	if (sc_if->sk_txdone)
		sc_if->sk_txdone(sc_if->sk_ctx);
}

static void
msk_fill_rx_ring(struct sk_if_softc *sc_if)
{
	u_int slots, used;

	/* if_rxr_get: up to two ring entries per packet */
	slots = (MSK_RX_RING_CNT / 2 - 1) - sc_if->sk_cdata.sk_rx_inuse;

	while (slots > 0) {
		used = msk_newbuf(sc_if);
		if (used == 0)
			break;

		slots -= used;
		sc_if->sk_cdata.sk_rx_inuse++;
	}
}

void
msk_fill_rx_tick(struct sk_if_softc *sc_if)
{
	if (sc_if->sk_cdata.sk_rx_inuse == 0) {
		msk_fill_rx_ring(sc_if);
		__sync_synchronize();
		SK_IF_WRITE_2(sc_if, 0, SK_RXQ1_Y2_PREF_PUTIDX,
		    sc_if->sk_cdata.sk_rx_prod);
	}
}

void
msk_tick(struct sk_if_softc *sc_if)
{
	eephy_service(sc_if, MII_TICK);
	/*
	 * OpenBSD learns about a lost link from mii_phy_auto_timeout() and
	 * from ifconfig polling the media (msk_ifmedia_sts); nothing polls on
	 * macOS, so the tick does both: the pending autonegotiation is over and
	 * the status is read.
	 */
	sc_if->sk_mii.mii_flags &= ~MIIF_DOINGAUTO;
	eephy_service(sc_if, MII_POLLSTAT);
}

static void
msk_intr_yukon(struct sk_if_softc *sc_if)
{
	u_int8_t status;

	status = SK_IF_READ_1(sc_if, 0, SK_GMAC_ISR);
	/* RX overrun */
	if ((status & SK_GMAC_INT_RX_OVER) != 0) {
		SK_IF_WRITE_1(sc_if, 0, SK_RXMF1_CTRL_TEST,
		    SK_RFCTL_RX_FIFO_OVER);
	}
	/* TX underrun */
	if ((status & SK_GMAC_INT_TX_UNDER) != 0) {
		SK_IF_WRITE_1(sc_if, 0, SK_TXMF1_CTRL_TEST,
		    SK_TFCTL_TX_FIFO_UNDER);
	}
}

/* does this place of the status list hold a report nobody has read? */
int
msk_reported(struct sk_softc *sc, int place)
{
	volatile uint64_t *ring = sc->sk_status_ring;

	return (MSK_STATUS_OWN(lemtoh64(&ring[place])) != 0);
}

/*
 * The chip wrote status reports that never reached the list: it waits for
 * buffers nobody knows it used, and our list looks idle for ever. Its own
 * index says how far it wrote.
 */
int
msk_reports_lost(struct sk_softc *sc)
{
	u_int16_t at = sk_win_read_2(sc, SK_STAT_BMU_PUTIDX);

	__sync_synchronize();
	return (at < MSK_STATUS_RING_CNT && at != sc->sk_status_idx &&
	    !msk_reported(sc, sc->sk_status_idx));
}

/* The next buffer holds a frame, and no report is there for it: its place, or -1. True for a moment with every frame. */
int
msk_frame_waits(struct sk_if_softc *sc_if)
{
	int at, n;

	for (at = sc_if->sk_cdata.sk_rx_cons, n = 0; n < MSK_RX_RING_CNT; n++) {
		if (at == (int)sc_if->sk_cdata.sk_rx_prod)
			return (-1);
		if (sc_if->sk_cdata.sk_rx_busy[at])
			break;
		SK_INC(at, MSK_RX_RING_CNT);
	}
	if (n == MSK_RX_RING_CNT || *msk_rx_mark(sc_if, at) == MSK_BUF_MARK)
		return (-1);
	__sync_synchronize();
	return (msk_reported(sc_if->sk_softc, sc_if->sk_softc->sk_status_idx) ? -1 : at);
}

/*
 * The first part of msk_intr, for the primary interrupt filter: reading
 * SK_Y2_ISSR2 masks the interrupt until SK_Y2_ICR is written.
 */
int
msk_intr_filter(struct sk_softc *sc)
{
	u_int32_t		status;

	status = CSR_READ_4(sc, SK_Y2_ISSR2);
	if (status == 0xffffffff)
		return (0);
	if (status == 0) {
		CSR_WRITE_4(sc, SK_Y2_ICR, 2);
		return (0);
	}
	return (1);
}

/* returns the number of things it had to do */
int
msk_intr(struct sk_softc *sc)
{
	struct sk_if_softc	*sc_if0 = sc->sk_if[SK_PORT_A];
	struct sk_if_softc	*sc_if1 = sc->sk_if[SK_PORT_B];
	int			served = 0;
	u_int32_t		status;
	uint64_t		*ring = sc->sk_status_ring;
	uint64_t		desc;

	status = CSR_READ_4(sc, SK_ISR);

	if (sc_if0 && (status & SK_Y2_IMR_MAC1) &&
	    (sc_if0->if_flags & IFF_RUNNING)) {
		msk_intr_yukon(sc_if0);
	}

	if (sc_if1 && (status & SK_Y2_IMR_MAC2) &&
	    (sc_if1->if_flags & IFF_RUNNING)) {
		msk_intr_yukon(sc_if1);
	}

	if (sc_if0)
		sc_if0->sk_rx_count = 0;

	/* at most once round the list; the driver's timer finds the rest */
again:
	while (served < MSK_STATUS_RING_CNT &&
	    MSK_STATUS_OWN(desc = lemtoh64(&ring[sc->sk_status_idx]))) {
		unsigned int opcode, port;

		ring[sc->sk_status_idx] = htole64(0); /* clear ownership */

		opcode = MSK_STATUS_OPCODE(desc);
		switch (opcode) {
		case MSK_STATUS_OPCODE_RXSTAT:
			port = MSK_STATUS_RXSTAT_PORT(desc);
			if (sc->sk_if[port] != NULL)
				msk_rxeof(sc->sk_if[port],
				    MSK_STATUS_RXSTAT_LEN(desc),
				    MSK_STATUS_RXSTAT_STATUS(desc));
			break;
		case SK_Y2_STOPC_TXSTAT:
			if (sc_if0) {
				msk_txeof(sc_if0,
				    MSK_STATUS_TXIDX_PORTA(desc));
			}
			if (sc_if1) {
				msk_txeof(sc_if1,
				    MSK_STATUS_TXIDX_PORTB(desc));
			}
			break;
		default:
			if (!sc->sk_opsaid)
				printf("%s: opcode=0x%x\n", sc->sk_dvname, opcode);
			sc->sk_opsaid = true;
			/* time stamp, VLAN tag, checksums, hash: extras to a frame nobody asked for, harmless. Anything else
			 * stood where another report should be. */
			if (opcode < 0x61 || opcode > 0x67)
				sc->sk_wrong++;
			break;
		}
		served++;

		SK_INC(sc->sk_status_idx, MSK_STATUS_RING_CNT);
	}

	/*
	 * A report written after the last look and before this write would lose
	 * its interrupt: clear, have it reach the chip, then look once more.
	 */
	if (status & SK_Y2_IMR_BMU) {
		CSR_WRITE_4(sc, SK_STAT_BMU_CSR, SK_STAT_BMU_IRQ_CLEAR);
		status = CSR_READ_4(sc, SK_ISR) == 0xffffffff ? 0 :
		    status & ~SK_Y2_IMR_BMU;
		if (served < MSK_STATUS_RING_CNT &&
		    msk_reported(sc, sc->sk_status_idx))
			goto again;
	}

	CSR_WRITE_4(sc, SK_Y2_ICR, 2);

	if (sc_if0 && sc_if0->sk_rx_count) {
		msk_fill_rx_ring(sc_if0);
		__sync_synchronize();
		SK_IF_WRITE_2(sc_if0, 0, SK_RXQ1_Y2_PREF_PUTIDX,
		    sc_if0->sk_cdata.sk_rx_prod);
	}

	return (served);
}

static void
msk_init_yukon(struct sk_if_softc *sc_if)
{
	u_int32_t		v;
	u_int16_t		reg;
	struct sk_softc		*sc;
	int			i;

	sc = sc_if->sk_softc;

	/* unused read of the interrupt source register */
	SK_IF_READ_2(sc_if, 0, SK_GMAC_ISR);

	/* an odd read (all ones) is not written back */
	reg = SK_YU_READ_2(sc_if, YUKON_PAR);
	if (reg != 0xffff) {
		/* MIB Counter Clear Mode set */
		reg |= YU_PAR_MIB_CLR;
		SK_YU_WRITE_2(sc_if, YUKON_PAR, reg);

		/* MIB Counter Clear Mode clear */
		reg &= ~YU_PAR_MIB_CLR;
		SK_YU_WRITE_2(sc_if, YUKON_PAR, reg);
	}

	/* receive control reg */
	SK_YU_WRITE_2(sc_if, YUKON_RCR, YU_RCR_CRCR);

	/* transmit parameter register */
	SK_YU_WRITE_2(sc_if, YUKON_TPR, YU_TPR_JAM_LEN(0x3) |
		      YU_TPR_JAM_IPG(0xb) | YU_TPR_JAM2DATA_IPG(0x1a) );

	/* serial mode register */
	reg = YU_SMR_DATA_BLIND(0x1c) |
	      YU_SMR_MFL_VLAN |
	      YU_SMR_IPG_DATA(0x1e);

	if (sc->sk_type != SK_YUKON_FE &&
	    sc->sk_type != SK_YUKON_FE_P)
		reg |= YU_SMR_MFL_JUMBO;

	SK_YU_WRITE_2(sc_if, YUKON_SMR, reg);

	/* Setup Yukon's address */
	for (i = 0; i < 3; i++) {
		/* Write Source Address 1 (unicast filter) */
		SK_YU_WRITE_2(sc_if, YUKON_SAL1 + i * 4,
			      sc_if->sk_enaddr[i * 2] |
			      sc_if->sk_enaddr[i * 2 + 1] << 8);
	}

	for (i = 0; i < 3; i++) {
		int again = 3;

		do reg = sk_win_read_2(sc_if->sk_softc,
				    SK_MAC1_0 + i * 2 + sc_if->sk_port * 8);
		while (reg == 0xffff && --again);
		SK_YU_WRITE_2(sc_if, YUKON_SAL2 + i * 4, reg);
	}

	/* Program promiscuous mode and multicast filters */
	msk_iff(sc_if);

	/* enable interrupt mask for counter overflows */
	SK_YU_WRITE_2(sc_if, YUKON_TIMR, 0);
	SK_YU_WRITE_2(sc_if, YUKON_RIMR, 0);
	SK_YU_WRITE_2(sc_if, YUKON_TRIMR, 0);

	/* Configure RX MAC FIFO Flush Mask */
	v = YU_RXSTAT_FOFL | YU_RXSTAT_CRCERR | YU_RXSTAT_MIIERR |
	    YU_RXSTAT_BADFC | YU_RXSTAT_GOODFC | YU_RXSTAT_RUNT |
	    YU_RXSTAT_JABBER;
	SK_IF_WRITE_2(sc_if, 0, SK_RXMF1_FLUSH_MASK, v);

	/* Configure RX MAC FIFO */
	SK_IF_WRITE_1(sc_if, 0, SK_RXMF1_CTRL_TEST, SK_RFCTL_RESET_CLEAR);
	SK_IF_WRITE_2(sc_if, 0, SK_RXMF1_CTRL_TEST, SK_RFCTL_OPERATION_ON |
	    SK_RFCTL_FIFO_FLUSH_ON);

	/* Increase flush threshold to 64 bytes */
	SK_IF_WRITE_2(sc_if, 0, SK_RXMF1_FLUSH_THRESHOLD,
	    SK_RFCTL_FIFO_THRESHOLD + 1);

	/* Configure TX MAC FIFO */
	SK_IF_WRITE_1(sc_if, 0, SK_TXMF1_CTRL_TEST, SK_TFCTL_RESET_CLEAR);
	SK_IF_WRITE_2(sc_if, 0, SK_TXMF1_CTRL_TEST, SK_TFCTL_OPERATION_ON);

	SK_YU_WRITE_2(sc_if, YUKON_GPCR, YU_GPCR_TXEN | YU_GPCR_RXEN);
}

/* mii_mediachg */
void
msk_mediachg(struct sk_if_softc *sc_if)
{
	if (sc_if->sk_mii.mii_phy >= 0)
		eephy_service(sc_if, MII_MEDIACHG);
}

/*
 * Note that to properly initialize any part of the GEnesis chip,
 * you first have to take it out of reset mode.
 * 0: the chip did not take it; it is stopped.
 */
int
msk_init(struct sk_if_softc *sc_if)
{
	struct sk_softc		*sc = sc_if->sk_softc;

	/* Cancel pending I/O and free all RX/TX buffers. */
	msk_stop(sc_if, 0);

	/* Configure I2C registers */

	/* Configure XMAC(s) */
	msk_init_yukon(sc_if);
	sc_if->if_flags |= IFF_UP;
	msk_mediachg(sc_if);

	/* Configure transmit arbiter(s) */
	SK_IF_WRITE_1(sc_if, 0, SK_TXAR1_COUNTERCTL, SK_TXARCTL_ON);

	/* Configure RAMbuffers */
	SK_IF_WRITE_4(sc_if, 0, SK_RXRB1_CTLTST, SK_RBCTL_UNRESET);
	SK_IF_WRITE_4(sc_if, 0, SK_RXRB1_START, sc_if->sk_rx_ramstart);
	SK_IF_WRITE_4(sc_if, 0, SK_RXRB1_WR_PTR, sc_if->sk_rx_ramstart);
	SK_IF_WRITE_4(sc_if, 0, SK_RXRB1_RD_PTR, sc_if->sk_rx_ramstart);
	SK_IF_WRITE_4(sc_if, 0, SK_RXRB1_END, sc_if->sk_rx_ramend);
	SK_IF_WRITE_4(sc_if, 0, SK_RXRB1_CTLTST, SK_RBCTL_ON);

	SK_IF_WRITE_4(sc_if, 1, SK_TXRBA1_CTLTST, SK_RBCTL_UNRESET);
	SK_IF_WRITE_4(sc_if, 1, SK_TXRBA1_CTLTST, SK_RBCTL_STORENFWD_ON);
	SK_IF_WRITE_4(sc_if, 1, SK_TXRBA1_START, sc_if->sk_tx_ramstart);
	SK_IF_WRITE_4(sc_if, 1, SK_TXRBA1_WR_PTR, sc_if->sk_tx_ramstart);
	SK_IF_WRITE_4(sc_if, 1, SK_TXRBA1_RD_PTR, sc_if->sk_tx_ramstart);
	SK_IF_WRITE_4(sc_if, 1, SK_TXRBA1_END, sc_if->sk_tx_ramend);
	SK_IF_WRITE_4(sc_if, 1, SK_TXRBA1_CTLTST, SK_RBCTL_ON);

	/* Configure BMUs */
	SK_IF_WRITE_4(sc_if, 0, SK_RXQ1_BMU_CSR, 0x00000016);
	SK_IF_WRITE_4(sc_if, 0, SK_RXQ1_BMU_CSR, 0x00000d28);
	SK_IF_WRITE_4(sc_if, 0, SK_RXQ1_BMU_CSR, 0x00000080);
	SK_IF_WRITE_4(sc_if, 0, SK_RXQ1_WATERMARK, 0x00000600);

	SK_IF_WRITE_4(sc_if, 1, SK_TXQA1_BMU_CSR, 0x00000016);
	SK_IF_WRITE_4(sc_if, 1, SK_TXQA1_BMU_CSR, 0x00000d28);
	SK_IF_WRITE_4(sc_if, 1, SK_TXQA1_BMU_CSR, 0x00000080);
	SK_IF_WRITE_4(sc_if, 1, SK_TXQA1_WATERMARK, 0x00000600);

	/* Make sure the sync transmit queue is disabled. */
	SK_IF_WRITE_4(sc_if, 1, SK_TXRBS1_CTLTST, SK_RBCTL_RESET);

	/* Init descriptors */
	msk_init_rx_ring(sc_if);
	msk_init_tx_ring(sc_if);
	__sync_synchronize();

	/* Initialize prefetch engine. */
	SK_IF_WRITE_4(sc_if, 0, SK_RXQ1_Y2_PREF_CSR, 0x00000001);
	SK_IF_WRITE_4(sc_if, 0, SK_RXQ1_Y2_PREF_CSR, 0x00000002);
	SK_IF_WRITE_2(sc_if, 0, SK_RXQ1_Y2_PREF_LIDX, MSK_RX_RING_CNT - 1);
	SK_IF_WRITE_4(sc_if, 0, SK_RXQ1_Y2_PREF_ADDRLO,
	    (uint32_t)MSK_RX_RING_ADDR(sc_if, 0));
	SK_IF_WRITE_4(sc_if, 0, SK_RXQ1_Y2_PREF_ADDRHI,
	    (u_int64_t)MSK_RX_RING_ADDR(sc_if, 0) >> 32);
	SK_IF_WRITE_4(sc_if, 0, SK_RXQ1_Y2_PREF_CSR, 0x00000008);
	SK_IF_READ_4(sc_if, 0, SK_RXQ1_Y2_PREF_CSR);

	SK_IF_WRITE_4(sc_if, 1, SK_TXQA1_Y2_PREF_CSR, 0x00000001);
	SK_IF_WRITE_4(sc_if, 1, SK_TXQA1_Y2_PREF_CSR, 0x00000002);
	SK_IF_WRITE_2(sc_if, 1, SK_TXQA1_Y2_PREF_LIDX, MSK_TX_RING_CNT - 1);
	SK_IF_WRITE_4(sc_if, 1, SK_TXQA1_Y2_PREF_ADDRLO,
	    (uint32_t)MSK_TX_RING_ADDR(sc_if, 0));
	SK_IF_WRITE_4(sc_if, 1, SK_TXQA1_Y2_PREF_ADDRHI,
	    (u_int64_t)MSK_TX_RING_ADDR(sc_if, 0) >> 32);
	/* A chip that stopped taking writes on the way still has the addresses it had before, or none. */
	if (!msk_takes_writes(sc) || !anaInTime(&sc->sk_card)) {
		msk_stop(sc_if, 0);
		return (0);
	}
	/* Both rings' and the status list's (mskc_reset) addresses are ours; the units fetch once they have a put index. */
	if (sc_if->sk_busmaster)
		sc_if->sk_busmaster(sc_if->sk_ctx, 1);
	SK_IF_WRITE_4(sc_if, 1, SK_TXQA1_Y2_PREF_CSR, 0x00000008);
	SK_IF_READ_4(sc_if, 1, SK_TXQA1_Y2_PREF_CSR);

	SK_IF_WRITE_2(sc_if, 0, SK_RXQ1_Y2_PREF_PUTIDX,
	    sc_if->sk_cdata.sk_rx_prod);

	/*
	 * tell the chip the tx ring is empty for now. the first
	 * msk_start will end up posting the ADDR64 tx descriptor
	 * that resets the high address.
	 */
	SK_IF_WRITE_2(sc_if, 1, SK_TXQA1_Y2_PREF_PUTIDX, 0);

	/* Configure interrupt handling; an interrupt taken as the chip was stopped may have left it masked */
	CSR_WRITE_4(sc, SK_Y2_ICR, 2);
	if (sc_if->sk_port == SK_PORT_A)
		sc->sk_intrmask |= SK_Y2_INTRS1;
	else
		sc->sk_intrmask |= SK_Y2_INTRS2;
	sc->sk_intrmask |= SK_Y2_IMR_BMU;
	CSR_WRITE_4(sc, SK_IMR, sc->sk_intrmask);

	sc->sk_wrong = 0;
	sc->sk_waitfails = 0;
	sc_if->if_flags |= IFF_RUNNING;
	return (1);
}

void
msk_stop(struct sk_if_softc *sc_if, int softonly)
{
	struct sk_softc		*sc = sc_if->sk_softc;

	sc_if->if_flags &= ~IFF_RUNNING;

	/* Stop transfer of Tx descriptors */

	/* Stop transfer of Rx descriptors */

	if (!softonly && anaAnswers(&sc->sk_card)) {
		/* Turn off various components of this interface. */
		SK_IF_WRITE_1(sc_if,0, SK_RXMF1_CTRL_TEST, SK_RFCTL_RESET_SET);
		SK_IF_WRITE_1(sc_if,0, SK_TXMF1_CTRL_TEST, SK_TFCTL_RESET_SET);
		SK_IF_WRITE_4(sc_if, 0, SK_RXQ1_BMU_CSR, SK_RXBMU_OFFLINE);
		SK_IF_WRITE_4(sc_if, 0, SK_RXRB1_CTLTST, SK_RBCTL_RESET|SK_RBCTL_OFF);
		SK_IF_WRITE_4(sc_if, 1, SK_TXQA1_BMU_CSR, SK_TXBMU_OFFLINE);
		SK_IF_WRITE_4(sc_if, 1, SK_TXRBA1_CTLTST, SK_RBCTL_RESET|SK_RBCTL_OFF);
		SK_IF_WRITE_1(sc_if, 0, SK_TXAR1_COUNTERCTL, SK_TXARCTL_OFF);
		SK_IF_WRITE_1(sc_if, 0, SK_RXLED1_CTL, SK_RXLEDCTL_COUNTER_STOP);
		SK_IF_WRITE_1(sc_if, 0, SK_TXLED1_CTL, SK_TXLEDCTL_COUNTER_STOP);
		SK_IF_WRITE_1(sc_if, 0, SK_LINKLED1_CTL, SK_LINKLED_OFF);
		SK_IF_WRITE_1(sc_if, 0, SK_LINKLED1_CTL, SK_LINKLED_LINKSYNC_OFF);

		SK_IF_WRITE_4(sc_if, 0, SK_RXQ1_Y2_PREF_CSR, 0x00000001);
		SK_IF_WRITE_4(sc_if, 1, SK_TXQA1_Y2_PREF_CSR, 0x00000001);

		/* Disable interrupts */
		if (sc_if->sk_port == SK_PORT_A)
			sc->sk_intrmask &= ~SK_Y2_INTRS1;
		else
			sc->sk_intrmask &= ~SK_Y2_INTRS2;
		CSR_WRITE_4(sc, SK_IMR, sc->sk_intrmask);
	}
	sc->sk_intrmask = 0;
	if (sc_if->sk_busmaster)
		sc_if->sk_busmaster(sc_if->sk_ctx, 0);

	/* Free RX and TX mbufs still in the queues. */
	memset(sc_if->sk_cdata.sk_rx_busy, 0, sizeof(sc_if->sk_cdata.sk_rx_busy));
	sc_if->sk_cdata.sk_rx_inuse = 0;
	sc_if->sk_cdata.sk_rx_prod = 0;
	sc_if->sk_cdata.sk_rx_cons = 0;

	memset(sc_if->sk_cdata.sk_tx_busy, 0, sizeof(sc_if->sk_cdata.sk_tx_busy));
}
