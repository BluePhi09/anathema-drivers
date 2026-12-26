/*	$OpenBSD: if_bge.c,v 1.409 2026/09/18 17:15:51 bluhm Exp $	*/

/*
 * Copyright (c) 2001 Wind River Systems
 * Copyright (c) 1997, 1998, 1999, 2001
 *	Bill Paul <wpaul@windriver.com>.  All rights reserved.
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
 * $FreeBSD: if_bge.c,v 1.25 2002/11/14 23:54:49 sam Exp $
 */

/*
 * Broadcom BCM57xx/BCM590x family ethernet driver for OpenBSD.
 *
 * Written by Bill Paul <wpaul@windriver.com>
 * Senior Engineer, Wind River Systems
 */

/*
 * AnathemaBGE: OpenBSD's sys/dev/pci/if_bge.c at the revision above, ported
 * to macOS 27's kernel for the BCM57765 family (BCM57761, 57762, 57765, 57766,
 * 57781, 57782, 57785, 57786, 57791, 57795: the parts that read their chip id
 * from the "gen 1.5" product id register). The hardware handling (chip
 * identification and flags, reset and the bootcode handshake, chipinit,
 * blockinit, init, stop, filters, interrupt and status block handling, the
 * receive and send rings, MII access, link updates, statistics registers)
 * follows if_bge.c function by function, with the code paths for these chips
 * kept and the others left out. What changed:
 *  - mbufs and bus_dma maps: every ring slot owns a fixed 2 KB DMA buffer
 *    (AnathemaBGE.cpp allocates them); frames are copied into it for transmit
 *    and out of it on receive (sc_input), one send BD per frame.
 *  - ifnet, ifqueue, if_rxr, timeouts and kstat become fields and callbacks
 *    in struct bge_softc that AnathemaBGE.cpp services; locking is IOKit's
 *    work loop, so the spl/barrier/KERNEL_LOCK calls are gone.
 *  - no APE, ASF, jumbo ring, hardware VLAN tagging, TX checksum offload or
 *    wake-on-LAN: none of these chips has an APE, and the macOS side does not
 *    ask for the rest.
 *  - ifmedia/mii(4) calls go to the brgphy(4) port in brgphy.cpp.
 */

#include "bge_var.h"

void bge_link_upd(struct bge_softc *sc);

#define PCI_COMMAND_STATUS_REG          0x04
#define PCI_COMMAND_INVALIDATE_ENABLE   0x00000010
#define PCI_PCIE_DCSR                   0x08
#define PCI_PCIE_DCSR_ERO               0x00000010
#define PCI_PCIE_DCSR_ENS               0x00000800
#define PCI_PCIE_DCSR_MPS               0x00007000
#define PCI_PCIE_DCSR_CEE               0x00010000
#define PCI_PCIE_DCSR_NFE               0x00020000
#define PCI_PCIE_DCSR_FEE               0x00040000
#define PCI_PCIE_DCSR_URE               0x00080000
#define PCI_PWR_D0                      0
#define PCI_PWR_D1                      1
#define PCI_PWR_D2                      2
#define PCI_PWR_D3                      3

/* chip revisions this port drives (if_bge.c bge_revisions/bge_majorrevs) */
static const struct bge_revision {
	u_int32_t		br_chipid;
	const char		*br_name;
} bge_revisions[] = {
	{ BGE_CHIPID_BCM57765_A0, "BCM57765 A0" },
	{ BGE_CHIPID_BCM57765_B0, "BCM57765 B0" },
	{ BGE_CHIPID_BCM57766_A0, "BCM57766 A0" },
	{ BGE_CHIPID_BCM57766_A1, "BCM57766 A1" },
	{ 0, NULL }
}, bge_majorrevs[] = {
	{ BGE_ASICREV_BCM57765, "unknown BCM57765" },
	{ BGE_ASICREV_BCM57766, "unknown BCM57766" },
	{ 0, NULL }
};

const char *
bge_chipname(struct bge_softc *sc)
{
	const struct bge_revision *br;

	for (br = bge_revisions; br->br_name != NULL; br++)
		if (br->br_chipid == sc->bge_chipid)
			return (br->br_name);
	for (br = bge_majorrevs; br->br_name != NULL; br++)
		if (br->br_chipid == BGE_ASICREV(sc->bge_chipid))
			return (br->br_name);
	return ("unknown Broadcom chip");
}

static u_int32_t
bge_readmem_ind(struct bge_softc *sc, int off)
{
	struct pci_attach_args	*pa = &(sc->bge_pa);
	u_int32_t val;

	pci_conf_write(pa->pa_pc, pa->pa_tag, BGE_PCI_MEMWIN_BASEADDR, off);
	val = pci_conf_read(pa->pa_pc, pa->pa_tag, BGE_PCI_MEMWIN_DATA);
	pci_conf_write(pa->pa_pc, pa->pa_tag, BGE_PCI_MEMWIN_BASEADDR, 0);
	return (val);
}

static void
bge_writemem_ind(struct bge_softc *sc, int off, int val)
{
	struct pci_attach_args	*pa = &(sc->bge_pa);

	pci_conf_write(pa->pa_pc, pa->pa_tag, BGE_PCI_MEMWIN_BASEADDR, off);
	pci_conf_write(pa->pa_pc, pa->pa_tag, BGE_PCI_MEMWIN_DATA, val);
	pci_conf_write(pa->pa_pc, pa->pa_tag, BGE_PCI_MEMWIN_BASEADDR, 0);
}

static void
bge_writembx(struct bge_softc *sc, int off, int val)
{
	CSR_WRITE_4(sc, off, val);
}

/*
 * At the start of whatever may wait for the chip: how long it may in all, and whether the card is there. The register is the
 * mirror of a configuration word with the chip's revision in it, never all ones.
 */
bool
bge_begin(struct bge_softc *sc, uint32_t milliseconds)
{
	sc->sc_card.alive = (volatile uint32_t *)(sc->bge_bhandle +
	    BGE_PCI_MISC_CTL);
	return (anaBegin(&sc->sc_card, milliseconds));
}

/*
 * The register also drives the general purpose pins, on some boards
 * the EEPROM's write protection: never write an odd read back.
 */
static bool
bge_mlc_set(struct bge_softc *sc, u_int32_t bit)
{
	u_int32_t val;

	if (!anaSteady((volatile uint32_t *)(sc->bge_bhandle +
	    BGE_MISC_LOCAL_CTL), &val))
		return (false);
	CSR_WRITE_4(sc, BGE_MISC_LOCAL_CTL, val | bit);
	return (true);
}

/*
 * Read a byte of data stored in the EEPROM at address 'addr.' The
 * BCM570x supports both the traditional bitbang interface and an
 * auto access interface for reading the EEPROM. We use the auto
 * access method.
 */
static u_int8_t
bge_eeprom_getbyte(struct bge_softc *sc, int addr, u_int8_t *dest)
{
	int i;
	u_int32_t byte = 0;

	/*
	 * Enable use of auto EEPROM access so we can avoid
	 * having to use the bitbang method.
	 */
	if (!bge_mlc_set(sc, BGE_MLC_AUTO_EEPROM)) {
		BGE_SAY(sc, "local control register reads differently every time");
		return (1);
	}

	/* Reset the EEPROM, load the clock period. */
	CSR_WRITE_4(sc, BGE_EE_ADDR,
	    BGE_EEADDR_RESET|BGE_EEHALFCLK(BGE_HALFCLK_384SCL));
	DELAY(20);

	/* Issue the read EEPROM command. */
	CSR_WRITE_4(sc, BGE_EE_ADDR, BGE_EE_READCMD | addr);

	/* Wait for completion */
	for(i = 0; i < BGE_TIMEOUT * 10 && BGE_WAITS(sc); i++) {
		DELAY(10);
		if (CSR_READ_4(sc, BGE_EE_ADDR) & BGE_EEADDR_DONE)
			break;
	}

	if (!(CSR_READ_4(sc, BGE_EE_ADDR) & BGE_EEADDR_DONE) || !BGE_WAITS(sc)) {
		BGE_SAY(sc, "eeprom read timed out");
		return (1);
	}

	/* Get result. */
	byte = CSR_READ_4(sc, BGE_EE_DATA);

	*dest = (byte >> ((addr % 4) * 8)) & 0xFF;

	return (0);
}

/*
 * Read a sequence of bytes from the EEPROM.
 */
static int
bge_read_eeprom(struct bge_softc *sc, char *dest, int off, int cnt)
{
	int i, error = 0;
	u_int8_t byte = 0;

	for (i = 0; i < cnt; i++) {
		error = bge_eeprom_getbyte(sc, off + i, &byte);
		if (error)
			break;
		*(dest + i) = byte;
	}

	return (error ? 1 : 0);
}

int
bge_miibus_readreg(struct bge_softc *sc, int phy, int reg)
{
	u_int32_t val, autopoll;
	int i;

	/* Reading with autopolling on may trigger PCI errors */
	autopoll = CSR_READ_4(sc, BGE_MI_MODE);
	if (autopoll & BGE_MIMODE_AUTOPOLL) {
		BGE_STS_CLRBIT(sc, BGE_STS_AUTOPOLL);
		BGE_CLRBIT(sc, BGE_MI_MODE, BGE_MIMODE_AUTOPOLL);
		DELAY(80);
	}

	CSR_WRITE_4(sc, BGE_MI_COMM, BGE_MICMD_READ|BGE_MICOMM_BUSY|
	    BGE_MIPHY(phy)|BGE_MIREG(reg));
	CSR_READ_4(sc, BGE_MI_COMM); /* force write */

	for (i = 0; i < 200; i++) {
		delay(1);
		val = CSR_READ_4(sc, BGE_MI_COMM);
		if (!(val & BGE_MICOMM_BUSY))
			break;
		delay(10);
	}

	if (i == 200) {
		if (sc->sc_waitfails++ == 0)
			BGE_SAY(sc, "PHY read timed out");
		val = 0;
		goto done;
	}
	sc->sc_waitfails = 0;

	val = CSR_READ_4(sc, BGE_MI_COMM);

done:
	if (autopoll & BGE_MIMODE_AUTOPOLL) {
		BGE_STS_SETBIT(sc, BGE_STS_AUTOPOLL);
		BGE_SETBIT(sc, BGE_MI_MODE, BGE_MIMODE_AUTOPOLL);
		DELAY(80);
	}

	if (val & BGE_MICOMM_READFAIL)
		return (0);

	return (val & 0xFFFF);
}

void
bge_miibus_writereg(struct bge_softc *sc, int phy, int reg, int val)
{
	u_int32_t autopoll;
	int i;

	/* Reading with autopolling on may trigger PCI errors */
	autopoll = CSR_READ_4(sc, BGE_MI_MODE);
	if (autopoll & BGE_MIMODE_AUTOPOLL) {
		DELAY(40);
		BGE_STS_CLRBIT(sc, BGE_STS_AUTOPOLL);
		BGE_CLRBIT(sc, BGE_MI_MODE, BGE_MIMODE_AUTOPOLL);
		DELAY(40); /* 40 usec is supposed to be adequate */
	}

	CSR_WRITE_4(sc, BGE_MI_COMM, BGE_MICMD_WRITE|BGE_MICOMM_BUSY|
	    BGE_MIPHY(phy)|BGE_MIREG(reg)|val);
	CSR_READ_4(sc, BGE_MI_COMM); /* force write */

	for (i = 0; i < 200; i++) {
		delay(1);
		if (!(CSR_READ_4(sc, BGE_MI_COMM) & BGE_MICOMM_BUSY))
			break;
		delay(10);
	}

	if (autopoll & BGE_MIMODE_AUTOPOLL) {
		BGE_STS_SETBIT(sc, BGE_STS_AUTOPOLL);
		BGE_SETBIT(sc, BGE_MI_MODE, BGE_MIMODE_AUTOPOLL);
		DELAY(40);
	}

	if (i == 200) {
		if (sc->sc_waitfails++ == 0)
			BGE_SAY(sc, "PHY write timed out");
	}
}

void
bge_miibus_statchg(struct bge_softc *sc)
{
	u_int32_t mac_mode, rx_mode, tx_mode;

	/*
	 * Get flow control negotiation result.
	 */
	if (sc->mii_media_sel == BGE_MEDIA_AUTO &&
	    sc->mii_flow != sc->bge_flowflags)
		sc->bge_flowflags = sc->mii_flow;

	if (!BGE_STS_BIT(sc, BGE_STS_LINK) &&
	    sc->mii_media_status_active &&
	    sc->mii_media_active != BGE_MEDIA_NONE)
		BGE_STS_SETBIT(sc, BGE_STS_LINK);
	else if (BGE_STS_BIT(sc, BGE_STS_LINK) &&
	    (!sc->mii_media_status_active ||
	    sc->mii_media_active == BGE_MEDIA_NONE))
		BGE_STS_CLRBIT(sc, BGE_STS_LINK);

	if (sc->sc_linkchg)
		sc->sc_linkchg(sc->sc_ctx);

	if (!BGE_STS_BIT(sc, BGE_STS_LINK))
		return;

	/* Set the port mode (MII/GMII) to match the link speed. */
	mac_mode = CSR_READ_4(sc, BGE_MAC_MODE) &
	    ~(BGE_MACMODE_PORTMODE | BGE_MACMODE_HALF_DUPLEX);
	tx_mode = CSR_READ_4(sc, BGE_TX_MODE);
	rx_mode = CSR_READ_4(sc, BGE_RX_MODE);

	if (sc->mii_media_active == BGE_MEDIA_1000)
		mac_mode |= BGE_PORTMODE_GMII;
	else
		mac_mode |= BGE_PORTMODE_MII;

	/* Set MAC flow control behavior to match link flow control settings. */
	tx_mode &= ~BGE_TXMODE_FLOWCTL_ENABLE;
	rx_mode &= ~BGE_RXMODE_FLOWCTL_ENABLE;
	if (sc->mii_fdx) {
		if (sc->bge_flowflags & BGE_FLOW_TXPAUSE)
			tx_mode |= BGE_TXMODE_FLOWCTL_ENABLE;
		if (sc->bge_flowflags & BGE_FLOW_RXPAUSE)
			rx_mode |= BGE_RXMODE_FLOWCTL_ENABLE;
	} else
		mac_mode |= BGE_MACMODE_HALF_DUPLEX;

	CSR_WRITE_4(sc, BGE_MAC_MODE, mac_mode);
	DELAY(40);
	CSR_WRITE_4(sc, BGE_TX_MODE, tx_mode);
	CSR_WRITE_4(sc, BGE_RX_MODE, rx_mode);
}

/*
 * Initialize a standard receive ring descriptor.  (if_bge.c bge_newbuf: the
 * slot's own buffer instead of a fresh mbuf cluster, ETHER_ALIGN kept.)
 */
static int
bge_newbuf(struct bge_softc *sc, int i)
{
	struct bge_rx_bd	*r = &sc->bge_rx_std_ring[i];

	BGE_HOSTADDR(r->bge_addr, sc->bge_rx_buf_pa[i] + ETHER_ALIGN);
	r->bge_flags = BGE_RXBDFLAG_END;
	r->bge_len = sc->bge_rx_std_len - ETHER_ALIGN;
	r->bge_idx = i;
	OSSynchronizeIO();

	return (0);
}

/*
 * if_bge.c bge_fill_rx_ring_std: every slot but one is always posted, as
 * buffers never leave their slot.
 */
static void
bge_fill_rx_ring_std(struct bge_softc *sc, int count)
{
	int i;
	int post = 0;

	i = sc->bge_std;
	for (; count > 0; count--) {
		BGE_INC(i, BGE_STD_RX_RING_CNT);

		if (bge_newbuf(sc, i) != 0)
			break;

		sc->bge_std = i;
		post = 1;
	}

	if (post)
		bge_writembx(sc, BGE_MBX_RX_STD_PROD_LO, sc->bge_std);
}

static int
bge_init_rx_ring_std(struct bge_softc *sc)
{
	int i;

	if (sc->bge_flags & BGE_RXRING_VALID)
		return (0);

	for (i = 0; i < BGE_STD_RX_RING_CNT; i++)
		bzero(&sc->bge_rx_std_ring[i], sizeof(struct bge_rx_bd));

	sc->bge_std = BGE_STD_RX_RING_CNT - 1;

	bge_fill_rx_ring_std(sc, BGE_STD_RX_RING_CNT - 1);

	sc->bge_flags |= BGE_RXRING_VALID;

	return (0);
}

static void
bge_free_rx_ring_std(struct bge_softc *sc)
{
	int i;

	if (!(sc->bge_flags & BGE_RXRING_VALID))
		return;

	for (i = 0; i < BGE_STD_RX_RING_CNT; i++)
		bzero(&sc->bge_rx_std_ring[i], sizeof(struct bge_rx_bd));

	sc->bge_flags &= ~BGE_RXRING_VALID;
}

static void
bge_free_tx_ring(struct bge_softc *sc)
{
	int i;

	if (!(sc->bge_flags & BGE_TXRING_VALID))
		return;

	for (i = 0; i < BGE_TX_RING_CNT; i++) {
		sc->bge_tx_used[i] = 0;
		bzero(&sc->bge_tx_ring[i], sizeof(struct bge_tx_bd));
	}

	sc->bge_flags &= ~BGE_TXRING_VALID;
}

static int
bge_init_tx_ring(struct bge_softc *sc)
{
	if (sc->bge_flags & BGE_TXRING_VALID)
		return (0);

	sc->bge_txcnt = 0;
	sc->bge_tx_saved_considx = 0;

	/* Initialize transmit producer index for host-memory send ring. */
	sc->bge_tx_prodidx = 0;
	bge_writembx(sc, BGE_MBX_TX_HOST_PROD0_LO, sc->bge_tx_prodidx);

	/* NIC-memory send ring not used; initialize to zero. */
	bge_writembx(sc, BGE_MBX_TX_NIC_PROD0_LO, 0);

	sc->bge_flags |= BGE_TXRING_VALID;

	return (0);
}

/* ether_crc32_le (OpenBSD net/if_ethersubr.c), bitwise */
static u_int32_t
bge_crc32_le(const u_int8_t *buf, int len)
{
	u_int32_t c = 0xffffffff;
	int i, b;

	for (i = 0; i < len; i++) {
		c ^= buf[i];
		for (b = 0; b < 8; b++)
			c = (c >> 1) ^ ((c & 1) ? 0xedb88320 : 0);
	}
	return (c);
}

void
bge_iff(struct bge_softc *sc)
{
	u_int8_t		hashes[16];
	u_int32_t		h, rxmode;
	int			i;

	/* First, zot all the existing filters. */
	rxmode = CSR_READ_4(sc, BGE_RX_MODE) & ~BGE_RXMODE_RX_PROMISC;
	memset(hashes, 0x00, sizeof(hashes));

	if (sc->sc_promisc) {
		rxmode |= BGE_RXMODE_RX_PROMISC;
	} else if (sc->sc_allmulti) {
		memset(hashes, 0xff, sizeof(hashes));
	} else {
		for (i = 0; i < sc->sc_mcast_cnt; i++) {
			h = bge_crc32_le(sc->sc_mcast[i], ETHER_ADDR_LEN);

			hashes[(h & 0x7F) >> 3] |= 1 << (h & 7);
		}
	}

	for (i = 0; i < 4; i++)
		CSR_WRITE_4(sc, BGE_MAR0 + i * 4,
		    hashes[i * 4] | hashes[i * 4 + 1] << 8 |
		    hashes[i * 4 + 2] << 16 | (u_int32_t)hashes[i * 4 + 3] << 24);
	CSR_WRITE_4(sc, BGE_RX_MODE, rxmode);
}

/* no bge_asf_mode and no APE on these chips: bge(4)'s signature hooks do nothing */
static void bge_sig_pre_reset(struct bge_softc *sc, int type) { }
static void bge_sig_post_reset(struct bge_softc *sc, int type) { }
static void bge_sig_legacy(struct bge_softc *sc, int type) { }

static u_int32_t
bge_dma_swap_options(struct bge_softc *sc)
{
	u_int32_t dma_options = BGE_DMA_SWAP_OPTIONS;

	return (dma_options);
}

/*
 * Do endian, PCI and DMA initialization.
 */
static void
bge_chipinit(struct bge_softc *sc)
{
	struct pci_attach_args	*pa = &(sc->bge_pa);
	u_int32_t dma_rw_ctl, misc_ctl, mode_ctl;
	int i;

	/* Set endianness before we access any non-PCI registers. */
	misc_ctl = BGE_INIT;
	if (sc->bge_flags & BGE_TAGGED_STATUS)
		misc_ctl |= BGE_PCIMISCCTL_TAGGED_STATUS;
	pci_conf_write(pa->pa_pc, pa->pa_tag, BGE_PCI_MISC_CTL,
	    misc_ctl);

	/*
	 * Clear the MAC statistics block in the NIC's
	 * internal memory.
	 */
	for (i = BGE_STATS_BLOCK;
	    i < BGE_STATS_BLOCK_END + 1; i += sizeof(u_int32_t))
		BGE_MEMWIN_WRITE(pa->pa_pc, pa->pa_tag, i, 0);

	for (i = BGE_STATUS_BLOCK;
	    i < BGE_STATUS_BLOCK_END + 1; i += sizeof(u_int32_t))
		BGE_MEMWIN_WRITE(pa->pa_pc, pa->pa_tag, i, 0);

	if (BGE_ASICREV(sc->bge_chipid) == BGE_ASICREV_BCM57765 ||
	    BGE_ASICREV(sc->bge_chipid) == BGE_ASICREV_BCM57766) {
		/*
		 * For the 57766 and non Ax versions of 57765, bootcode
		 * needs to setup the PCIE Fast Training Sequence (FTS)
		 * value to prevent transmit hangs.
		 */
		if (BGE_CHIPREV(sc->bge_chipid) != BGE_CHIPREV_57765_AX) {
		    CSR_WRITE_4(sc, BGE_CPMU_PADRNG_CTL,
			CSR_READ_4(sc, BGE_CPMU_PADRNG_CTL) |
			BGE_CPMU_PADRNG_CTL_RDIV2);
		}
	}

	/*
	 * Set up the PCI DMA control register.
	 */
	dma_rw_ctl = BGE_PCIDMARWCTL_RD_CMD_SHIFT(6) |
	    BGE_PCIDMARWCTL_WR_CMD_SHIFT(7);

	if (sc->bge_flags & BGE_PCIE) {
		if (sc->bge_mps >= 256)
			dma_rw_ctl |= BGE_PCIDMARWCTL_WR_WAT_SHIFT(7);
		else
			dma_rw_ctl |= BGE_PCIDMARWCTL_WR_WAT_SHIFT(3);
	} else {
		/* Conventional PCI bus: 256 bytes for read and write. */
		dma_rw_ctl |= BGE_PCIDMARWCTL_RD_WAT_SHIFT(7) |
		    BGE_PCIDMARWCTL_WR_WAT_SHIFT(7) | 0x0F;
	}

	if (BGE_IS_5717_PLUS(sc)) {
		dma_rw_ctl &= ~BGE_PCIDMARWCTL_DIS_CACHE_ALIGNMENT;
		if (sc->bge_chipid == BGE_CHIPID_BCM57765_A0)
			dma_rw_ctl &= ~BGE_PCIDMARWCTL_CRDRDR_RDMA_MRRS_MSK;

		/*
		 * Enable HW workaround for controllers that misinterpret
		 * a status tag update and leave interrupts permanently
		 * disabled.
		 */
		if (!BGE_IS_57765_PLUS(sc) &&
		    BGE_ASICREV(sc->bge_chipid) != BGE_ASICREV_BCM5717 &&
		    BGE_ASICREV(sc->bge_chipid) != BGE_ASICREV_BCM5762)
			dma_rw_ctl |= BGE_PCIDMARWCTL_TAGGED_STATUS_WA;
	}

	pci_conf_write(pa->pa_pc, pa->pa_tag, BGE_PCI_DMA_RW_CTL, dma_rw_ctl);

	/*
	 * Set up general mode register.
	 */
	mode_ctl = bge_dma_swap_options(sc);
	mode_ctl |= BGE_MODECTL_MAC_ATTN_INTR | BGE_MODECTL_HOST_SEND_BDS |
	    BGE_MODECTL_TX_NO_PHDR_CSUM;

	CSR_WRITE_4(sc, BGE_MODE_CTL, mode_ctl);

	/*
	 * Disable memory write invalidate.  Apparently it is not supported
	 * properly by these devices.
	 */
	PCI_CLRBIT(pa->pa_pc, pa->pa_tag, PCI_COMMAND_STATUS_REG,
	    PCI_COMMAND_INVALIDATE_ENABLE);

	/* Set the timer prescaler (always 66MHz) */
	CSR_WRITE_4(sc, BGE_MISC_CFG, BGE_32BITTIME_66MHZ);
}

static int
bge_blockinit(struct bge_softc *sc)
{
	volatile struct bge_rcb		rcbv, *rcb = &rcbv;
	uintptr_t		rcb_addr;
	bge_hostaddr		taddr;
	u_int32_t		dmactl, rdmareg, mimode, val;
	int			i, limit;

	/*
	 * Initialize the memory window pointer register so that
	 * we can access the first 32K of internal NIC RAM. This will
	 * allow us to set up the TX send ring RCBs and the RX return
	 * ring RCBs, plus other things which live in NIC memory.
	 */
	CSR_WRITE_4(sc, BGE_PCI_MEMWIN_BASEADDR, 0);

	/* Configure mbuf pool watermarks */
	/* new Broadcom docs strongly recommend these: */
	CSR_WRITE_4(sc, BGE_BMAN_MBUFPOOL_READDMA_LOWAT, 0x0);
	CSR_WRITE_4(sc, BGE_BMAN_MBUFPOOL_MACRX_LOWAT, 0x2a);
	CSR_WRITE_4(sc, BGE_BMAN_MBUFPOOL_HIWAT, 0xa0);

	/* Configure DMA resource watermarks */
	CSR_WRITE_4(sc, BGE_BMAN_DMA_DESCPOOL_LOWAT, 5);
	CSR_WRITE_4(sc, BGE_BMAN_DMA_DESCPOOL_HIWAT, 10);

	/* Enable buffer manager */
	val = BGE_BMANMODE_ENABLE | BGE_BMANMODE_LOMBUF_ATTN;
	CSR_WRITE_4(sc, BGE_BMAN_MODE, val);

	/* Poll for buffer manager start indication */
	for (i = 0; i < 2000; i++) {
		if (CSR_READ_4(sc, BGE_BMAN_MODE) & BGE_BMANMODE_ENABLE)
			break;
		DELAY(10);
	}

	if (i == 2000) {
		BGE_SAY(sc, "buffer manager failed to start");
		return (ENXIO);
	}

	/* Enable flow-through queues */
	CSR_WRITE_4(sc, BGE_FTQ_RESET, 0xFFFFFFFF);
	CSR_WRITE_4(sc, BGE_FTQ_RESET, 0);

	/* Wait until queue initialization is complete */
	for (i = 0; i < 2000; i++) {
		if (CSR_READ_4(sc, BGE_FTQ_RESET) == 0)
			break;
		DELAY(10);
	}

	if (i == 2000) {
		BGE_SAY(sc, "flow-through queue init failed");
		return (ENXIO);
	}

	/* Initialize the standard RX ring control block */
	BGE_HOSTADDR(rcb->bge_hostaddr, sc->bge_rx_std_ring_pa);
	/*
	 * Bits 31-16: Programmable ring size (2048, 1024, 512, .., 32)
	 * Bits 15-2 : Maximum RX frame size
	 * Bit 1     : 1 = Ring Disabled, 0 = Ring Enabled
	 * Bit 0     : Reserved
	 */
	rcb->bge_maxlen_flags =
	    BGE_RCB_MAXLEN_FLAGS(512, ETHER_MAX_DIX_LEN << 2);
	rcb->bge_nicaddr = BGE_STD_RX_RINGS;
	/* Write the standard receive producer ring control block. */
	CSR_WRITE_4(sc, BGE_RX_STD_RCB_HADDR_HI, rcb->bge_hostaddr.bge_addr_hi);
	CSR_WRITE_4(sc, BGE_RX_STD_RCB_HADDR_LO, rcb->bge_hostaddr.bge_addr_lo);
	CSR_WRITE_4(sc, BGE_RX_STD_RCB_MAXLEN_FLAGS, rcb->bge_maxlen_flags);
	CSR_WRITE_4(sc, BGE_RX_STD_RCB_NICADDR, rcb->bge_nicaddr);

	/* Reset the standard receive producer ring producer index. */
	bge_writembx(sc, BGE_MBX_RX_STD_PROD_LO, 0);

	/*
	 * The jumbo ring is not used by this port: leave its RCB
	 * disabled, as bge(4) does until the MTU asks for it.
	 */
	if (sc->bge_flags & BGE_JUMBO_RING) {
		CSR_WRITE_4(sc, BGE_RX_JUMBO_RCB_HADDR_HI, 0);
		CSR_WRITE_4(sc, BGE_RX_JUMBO_RCB_HADDR_LO, 0);
		CSR_WRITE_4(sc, BGE_RX_JUMBO_RCB_MAXLEN_FLAGS,
		    BGE_RCB_MAXLEN_FLAGS(0,
		    BGE_RCB_FLAG_USE_EXT_RX_BD | BGE_RCB_FLAG_RING_DISABLED));
		CSR_WRITE_4(sc, BGE_RX_JUMBO_RCB_NICADDR, BGE_JUMBO_RX_RINGS);
		bge_writembx(sc, BGE_MBX_RX_JUMBO_PROD_LO, 0);
	}

	/*
	 * The BD ring replenish thresholds control how often the
	 * hardware fetches new BD's from the producer rings in host
	 * memory.  Setting the value too low on a busy system can
	 * starve the hardware and reduce the throughput.
	 *
	 * Set the BD ring replenish thresholds. The recommended
	 * values are 1/8th the number of descriptors allocated to
	 * each ring, but since we try to avoid filling the entire
	 * ring we set these to the minimal value of 8.  This needs to
	 * be done on several of the supported chip revisions anyway,
	 * to work around HW bugs.
	 */
	CSR_WRITE_4(sc, BGE_RBDI_STD_REPL_THRESH, 8);
	if (sc->bge_flags & BGE_JUMBO_RING)
		CSR_WRITE_4(sc, BGE_RBDI_JUMBO_REPL_THRESH, 8);

	if (BGE_IS_5717_PLUS(sc)) {
		CSR_WRITE_4(sc, BGE_STD_REPL_LWM, 4);
		CSR_WRITE_4(sc, BGE_JUMBO_REPL_LWM, 4);
	}

	/*
	 * Disable all send rings by setting the 'ring disabled' bit
	 * in the flags field of all the TX send ring control blocks,
	 * located in NIC memory.
	 */
	limit = 2;	/* BGE_IS_57765_PLUS */
	rcb_addr = BGE_MEMWIN_START + BGE_SEND_RING_RCB;
	for (i = 0; i < limit; i++) {
		RCB_WRITE_4(sc, rcb_addr, bge_maxlen_flags,
		    BGE_RCB_MAXLEN_FLAGS(0, BGE_RCB_FLAG_RING_DISABLED));
		RCB_WRITE_4(sc, rcb_addr, bge_nicaddr, 0);
		rcb_addr += sizeof(struct bge_rcb);
	}

	/* Configure send ring RCB 0 (we use only the first ring) */
	rcb_addr = BGE_MEMWIN_START + BGE_SEND_RING_RCB;
	BGE_HOSTADDR(taddr, sc->bge_tx_ring_pa);
	RCB_WRITE_4(sc, rcb_addr, bge_hostaddr.bge_addr_hi, taddr.bge_addr_hi);
	RCB_WRITE_4(sc, rcb_addr, bge_hostaddr.bge_addr_lo, taddr.bge_addr_lo);
	RCB_WRITE_4(sc, rcb_addr, bge_nicaddr,
	    BGE_NIC_TXRING_ADDR(0, BGE_TX_RING_CNT));
	RCB_WRITE_4(sc, rcb_addr, bge_maxlen_flags,
	    BGE_RCB_MAXLEN_FLAGS(BGE_TX_RING_CNT, 0));

	/*
	 * Disable all receive return rings by setting the
	 * 'ring disabled' bit in the flags field of all the receive
	 * return ring control blocks, located in NIC memory.
	 */
	limit = 4;	/* BGE_IS_57765_PLUS */
	/* Disable all receive return rings */
	rcb_addr = BGE_MEMWIN_START + BGE_RX_RETURN_RING_RCB;
	for (i = 0; i < limit; i++) {
		RCB_WRITE_4(sc, rcb_addr, bge_hostaddr.bge_addr_hi, 0);
		RCB_WRITE_4(sc, rcb_addr, bge_hostaddr.bge_addr_lo, 0);
		RCB_WRITE_4(sc, rcb_addr, bge_maxlen_flags,
		    BGE_RCB_MAXLEN_FLAGS(sc->bge_return_ring_cnt,
			BGE_RCB_FLAG_RING_DISABLED));
		RCB_WRITE_4(sc, rcb_addr, bge_nicaddr, 0);
		bge_writembx(sc, BGE_MBX_RX_CONS0_LO +
		    (i * (sizeof(u_int64_t))), 0);
		rcb_addr += sizeof(struct bge_rcb);
	}

	/*
	 * Set up receive return ring 0.  Note that the NIC address
	 * for RX return rings is 0x0.  The return rings live entirely
	 * within the host, so the nicaddr field in the RCB isn't used.
	 */
	rcb_addr = BGE_MEMWIN_START + BGE_RX_RETURN_RING_RCB;
	BGE_HOSTADDR(taddr, sc->bge_rx_return_ring_pa);
	RCB_WRITE_4(sc, rcb_addr, bge_hostaddr.bge_addr_hi, taddr.bge_addr_hi);
	RCB_WRITE_4(sc, rcb_addr, bge_hostaddr.bge_addr_lo, taddr.bge_addr_lo);
	RCB_WRITE_4(sc, rcb_addr, bge_nicaddr, 0x00000000);
	RCB_WRITE_4(sc, rcb_addr, bge_maxlen_flags,
	    BGE_RCB_MAXLEN_FLAGS(sc->bge_return_ring_cnt, 0));

	/* Set random backoff seed for TX */
	CSR_WRITE_4(sc, BGE_TX_RANDOM_BACKOFF,
	    (sc->sc_enaddr[0] + sc->sc_enaddr[1] +
	     sc->sc_enaddr[2] + sc->sc_enaddr[3] +
	     sc->sc_enaddr[4] + sc->sc_enaddr[5]) &
	    BGE_TX_BACKOFF_SEED_MASK);

	/* Set inter-packet gap */
	val = 0x2620;
	CSR_WRITE_4(sc, BGE_TX_LENGTHS, val);

	/*
	 * Specify which ring to use for packets that don't match
	 * any RX rules.
	 */
	CSR_WRITE_4(sc, BGE_RX_RULES_CFG, 0x08);

	/*
	 * Configure number of RX lists. One interrupt distribution
	 * list, sixteen active lists, one bad frames class.
	 */
	CSR_WRITE_4(sc, BGE_RXLP_CFG, 0x181);

	/* Initialize RX list placement stats mask. */
	CSR_WRITE_4(sc, BGE_RXLP_STATS_ENABLE_MASK, 0x007BFFFF);
	CSR_WRITE_4(sc, BGE_RXLP_STATS_CTL, 0x1);

	/* Disable host coalescing until we get it set up */
	CSR_WRITE_4(sc, BGE_HCC_MODE, 0x00000000);

	/* Poll to make sure it's shut down. */
	for (i = 0; i < 2000; i++) {
		if (!(CSR_READ_4(sc, BGE_HCC_MODE) & BGE_HCCMODE_ENABLE))
			break;
		DELAY(10);
	}

	if (i == 2000) {
		BGE_SAY(sc, "host coalescing engine failed to idle");
		return (ENXIO);
	}

	/* Set up host coalescing defaults */
	CSR_WRITE_4(sc, BGE_HCC_RX_COAL_TICKS, sc->bge_rx_coal_ticks);
	CSR_WRITE_4(sc, BGE_HCC_TX_COAL_TICKS, sc->bge_tx_coal_ticks);
	CSR_WRITE_4(sc, BGE_HCC_RX_MAX_COAL_BDS, sc->bge_rx_max_coal_bds);
	CSR_WRITE_4(sc, BGE_HCC_TX_MAX_COAL_BDS, sc->bge_tx_max_coal_bds);
	CSR_WRITE_4(sc, BGE_HCC_RX_MAX_COAL_BDS_INT, 0);
	CSR_WRITE_4(sc, BGE_HCC_TX_MAX_COAL_BDS_INT, 0);

	/* Set up address of status block */
	BGE_HOSTADDR(taddr, sc->bge_status_block_pa);
	CSR_WRITE_4(sc, BGE_HCC_STATUSBLK_ADDR_HI, taddr.bge_addr_hi);
	CSR_WRITE_4(sc, BGE_HCC_STATUSBLK_ADDR_LO, taddr.bge_addr_lo);

	/* Reset, and both rings' and the status block's addresses are ours: the DMA engines below may start.
	 * A card that takes no writes still has other addresses: it must not transfer. */
	if (CSR_READ_4(sc, BGE_HCC_STATUSBLK_ADDR_HI) != taddr.bge_addr_hi ||
	    CSR_READ_4(sc, BGE_HCC_STATUSBLK_ADDR_LO) != taddr.bge_addr_lo ||
	    CSR_READ_4(sc, BGE_RX_STD_RCB_HADDR_HI) != rcb->bge_hostaddr.bge_addr_hi ||
	    CSR_READ_4(sc, BGE_RX_STD_RCB_HADDR_LO) != rcb->bge_hostaddr.bge_addr_lo ||
	    !anaInTime(&sc->sc_card))
		return (ETIMEDOUT);
	if (sc->sc_busmaster)
		sc->sc_busmaster(sc->sc_ctx, 1);

	sc->bge_status_block->bge_idx[0].bge_rx_prod_idx = 0;
	sc->bge_status_block->bge_idx[0].bge_tx_cons_idx = 0;

	/* Set up status block size. */
	val = BGE_STATBLKSZ_32BYTE;
	bzero(sc->bge_status_block, 32);

	/* Turn on host coalescing state machine */
	CSR_WRITE_4(sc, BGE_HCC_MODE, val | BGE_HCCMODE_ENABLE);

	/* Turn on RX BD completion state machine and enable attentions */
	CSR_WRITE_4(sc, BGE_RBDC_MODE,
	    BGE_RBDCMODE_ENABLE|BGE_RBDCMODE_ATTN);

	/* Turn on RX list placement state machine */
	CSR_WRITE_4(sc, BGE_RXLP_MODE, BGE_RXLPMODE_ENABLE);

	val = BGE_MACMODE_TXDMA_ENB | BGE_MACMODE_RXDMA_ENB |
	    BGE_MACMODE_RX_STATS_CLEAR | BGE_MACMODE_TX_STATS_CLEAR |
	    BGE_MACMODE_RX_STATS_ENB | BGE_MACMODE_TX_STATS_ENB |
	    BGE_MACMODE_FRMHDR_DMA_ENB;

	if (sc->bge_flags & BGE_FIBER_MII)
	    val |= BGE_PORTMODE_GMII;
	else
	    val |= BGE_PORTMODE_MII;

	/* Turn on DMA, clear stats */
	CSR_WRITE_4(sc, BGE_MAC_MODE, val);
	DELAY(40);

	/* Set misc. local control, enable interrupts on attentions */
	bge_mlc_set(sc, BGE_MLC_INTR_ONATTN);

	val = BGE_WDMAMODE_ENABLE|BGE_WDMAMODE_ALL_ATTNS;

	/* Enable host coalescing bug fix. */
	if (BGE_IS_5755_PLUS(sc))
		val |= BGE_WDMAMODE_STATUS_TAG_FIX;

	/* Turn on write DMA state machine */
	CSR_WRITE_4(sc, BGE_WDMA_MODE, val);
	DELAY(40);

	val = BGE_RDMAMODE_ENABLE|BGE_RDMAMODE_ALL_ATTNS;

	if (sc->bge_flags & BGE_PCIE)
		val |= BGE_RDMAMODE_FIFO_LONG_BURST;

	if (BGE_IS_5717_PLUS(sc) || BGE_IS_57765_PLUS(sc)) {
		rdmareg = BGE_RDMA_RSRVCTRL;
		dmactl = CSR_READ_4(sc, rdmareg);
		/*
		 * Enable fix for read DMA FIFO overruns.
		 * The fix is to limit the number of RX BDs
		 * the hardware would fetch at a time.
		 */
		CSR_WRITE_4(sc, rdmareg, dmactl |
		    BGE_RDMA_RSRVCTRL_FIFO_OFLW_FIX);
	}

	CSR_WRITE_4(sc, BGE_RDMA_MODE, val);
	DELAY(40);

	/* Turn on RX data completion state machine */
	CSR_WRITE_4(sc, BGE_RDC_MODE, BGE_RDCMODE_ENABLE);

	/* Turn on RX BD initiator state machine */
	CSR_WRITE_4(sc, BGE_RBDI_MODE, BGE_RBDIMODE_ENABLE);

	/* Turn on RX data and RX BD initiator state machine */
	CSR_WRITE_4(sc, BGE_RDBDI_MODE, BGE_RDBDIMODE_ENABLE);

	/* Turn on send BD completion state machine */
	CSR_WRITE_4(sc, BGE_SBDC_MODE, BGE_SBDCMODE_ENABLE);

	/* Turn on send data completion state machine */
	val = BGE_SDCMODE_ENABLE;
	CSR_WRITE_4(sc, BGE_SDC_MODE, val);

	/* Turn on send data initiator state machine */
	CSR_WRITE_4(sc, BGE_SDI_MODE, BGE_SDIMODE_ENABLE);

	/* Turn on send BD initiator state machine */
	CSR_WRITE_4(sc, BGE_SBDI_MODE, BGE_SBDIMODE_ENABLE);

	/* Turn on send BD selector state machine */
	CSR_WRITE_4(sc, BGE_SRS_MODE, BGE_SRSMODE_ENABLE);

	CSR_WRITE_4(sc, BGE_SDI_STATS_ENABLE_MASK, 0x007BFFFF);
	CSR_WRITE_4(sc, BGE_SDI_STATS_CTL,
	    BGE_SDISTATSCTL_ENABLE|BGE_SDISTATSCTL_FASTER);

	/* ack/clear link change events */
	CSR_WRITE_4(sc, BGE_MAC_STS, BGE_MACSTAT_SYNC_CHANGED |
	    BGE_MACSTAT_CFG_CHANGED | BGE_MACSTAT_MI_COMPLETE |
	    BGE_MACSTAT_LINK_CHANGED);

	/* Enable PHY auto polling (for MII/GMII only) */
	if ((sc->bge_flags & BGE_CPMU_PRESENT) != 0)
		mimode = BGE_MIMODE_500KHZ_CONST;
	else
		mimode = BGE_MIMODE_BASE;
	mimode |= BGE_MIMODE_PHYADDR(sc->bge_phy_addr);
	CSR_WRITE_4(sc, BGE_MI_MODE, mimode);

	/*
	 * Clear any pending link state attention.
	 * Otherwise some link state change events may be lost until attention
	 * is cleared by bge_intr() -> bge_link_upd() sequence.
	 * It's not necessary on newer BCM chips - perhaps enabling link
	 * state change attentions implies clearing pending attention.
	 */
	CSR_WRITE_4(sc, BGE_MAC_STS, BGE_MACSTAT_SYNC_CHANGED|
	    BGE_MACSTAT_CFG_CHANGED|BGE_MACSTAT_MI_COMPLETE|
	    BGE_MACSTAT_LINK_CHANGED);

	/* Enable link state change attentions. */
	BGE_SETBIT(sc, BGE_MAC_EVT_ENB, BGE_EVTENB_LINK_CHANGED);

	return (0);
}

static int
bge_reset(struct bge_softc *sc)
{
	struct pci_attach_args *pa = &sc->bge_pa;
	u_int32_t cachesize, command, devctl;
	u_int32_t reset, mac_mode, mac_mode_mask, val;
	void (*write_op)(struct bge_softc *, int, int);
	int i;

	/* what is read below goes back into configuration space: never the all ones of a card that is gone */
	if (!BGE_WAITS(sc) || !anaAnswers(&sc->sc_card))
		return (-1);

	mac_mode_mask = BGE_MACMODE_HALF_DUPLEX | BGE_MACMODE_PORTMODE;
	mac_mode = CSR_READ_4(sc, BGE_MAC_MODE) & mac_mode_mask;

	if (sc->bge_flags & BGE_PCIE)
		write_op = bge_writembx;
	else
		write_op = bge_writemem_ind;

	if (!(sc->bge_flags & BGE_NO_EEPROM)) {
		CSR_WRITE_4(sc, BGE_NVRAM_SWARB, BGE_NVRAMSWARB_SET1);
		for (i = 0; i < 8000 && BGE_WAITS(sc); i++) {
			if (CSR_READ_4(sc, BGE_NVRAM_SWARB) &
			    BGE_NVRAMSWARB_GNT1)
				break;
			DELAY(20);
		}
		if (i == 8000 || !BGE_WAITS(sc))
			BGE_SAY(sc, "nvram lock timed out");
	}

	cachesize = pci_conf_read(pa->pa_pc, pa->pa_tag, BGE_PCI_CACHESZ);
	command = pci_conf_read(pa->pa_pc, pa->pa_tag, BGE_PCI_CMD);
	if (command == 0xffffffff)
		return (-1);

	pci_conf_write(pa->pa_pc, pa->pa_tag, BGE_PCI_MISC_CTL,
	    BGE_PCIMISCCTL_INDIRECT_ACCESS | BGE_PCIMISCCTL_MASK_PCI_INTR |
	    BGE_PCIMISCCTL_ENDIAN_WORDSWAP | BGE_PCIMISCCTL_PCISTATE_RW);

	CSR_WRITE_4(sc, BGE_FASTBOOT_PC, 0);	/* BGE_IS_5755_PLUS */

	bge_writemem_ind(sc, BGE_SOFTWARE_GENCOMM, BGE_MAGIC_NUMBER);

	reset = BGE_MISCCFG_RESET_CORE_CLOCKS | BGE_32BITTIME_66MHZ;

	if (sc->bge_flags & BGE_PCIE) {
		CSR_WRITE_4(sc, BGE_MISC_CFG, (1<<29));
		reset |= (1<<29);
	}

	if (BGE_IS_5705_PLUS(sc) &&
	    (sc->bge_flags & BGE_CPMU_PRESENT) == 0)
		reset |= BGE_MISCCFG_KEEP_GPHY_POWER;

	write_op(sc, BGE_MISC_CFG, reset);

	if (sc->bge_flags & BGE_PCIE)
		DELAY(100 * 1000);
	else
		DELAY(1000);
	if (!anaAnswers(&sc->sc_card))
		return (-1);

	if (sc->bge_flags & BGE_PCIE) {
		devctl = pci_conf_read(pa->pa_pc, pa->pa_tag, sc->bge_expcap +
		    PCI_PCIE_DCSR);
		devctl &= ~(PCI_PCIE_DCSR_ERO | PCI_PCIE_DCSR_ENS);
		devctl = (devctl & ~PCI_PCIE_DCSR_MPS) | sc->bge_expmrq;
		devctl |= PCI_PCIE_DCSR_CEE | PCI_PCIE_DCSR_NFE |
		    PCI_PCIE_DCSR_FEE | PCI_PCIE_DCSR_URE;
		pci_conf_write(pa->pa_pc, pa->pa_tag, sc->bge_expcap +
		    PCI_PCIE_DCSR, devctl);
	}

	pci_conf_write(pa->pa_pc, pa->pa_tag, BGE_PCI_MISC_CTL,
	    BGE_PCIMISCCTL_INDIRECT_ACCESS | BGE_PCIMISCCTL_MASK_PCI_INTR |
	    BGE_PCIMISCCTL_ENDIAN_WORDSWAP | BGE_PCIMISCCTL_PCISTATE_RW);
	val = BGE_PCISTATE_ROM_ENABLE | BGE_PCISTATE_ROM_RETRY_ENABLE;
	pci_conf_write(pa->pa_pc, pa->pa_tag, BGE_PCI_PCISTATE, val);
	pci_conf_write(pa->pa_pc, pa->pa_tag, BGE_PCI_CACHESZ, cachesize);
	pci_conf_write(pa->pa_pc, pa->pa_tag, BGE_PCI_CMD, command);

	CSR_WRITE_4(sc, BGE_MARB_MODE, BGE_MARBMODE_ENABLE);

	CSR_WRITE_4(sc, BGE_MODE_CTL, bge_dma_swap_options(sc));

	val = CSR_READ_4(sc, BGE_MAC_MODE);
	val = (val & ~mac_mode_mask) | mac_mode;
	CSR_WRITE_4(sc, BGE_MAC_MODE, val);
	DELAY(40);

	/* a chip without firmware never answers and works all the same: one second, as in Linux, not ten */
	for (i = 0; i < BGE_TIMEOUT && BGE_WAITS(sc); i++) {
		val = bge_readmem_ind(sc, BGE_SOFTWARE_GENCOMM);
		if (val == ~BGE_MAGIC_NUMBER)
			break;
		DELAY(10);
	}

	if ((val != ~BGE_MAGIC_NUMBER) &&
	    (!(sc->bge_flags & BGE_NO_EEPROM)))
		BGE_SAY(sc, "firmware handshake timed out");
	if (sc->bge_chipid == BGE_CHIPID_BCM57765_A0)
		DELAY(10 * 1000);       /* XXX */
	return (BGE_WAITS(sc) ? 0 : -1);
}

/*
 * Identify the chip and get it ready (the hardware part of if_bge.c
 * bge_attach). The caller has set bge_bhandle, bge_pa, bge_expcap,
 * bge_mps/bge_expmrq for PCIe and BGE_MSI when MSI is used.
 */
int
bge_attach_chip(struct bge_softc *sc)
{
	struct pci_attach_args *pa = &sc->bge_pa;
	u_int32_t pm_ctl, mac_addr, hwcfg = 0;
	int gotenaddr = 0;

	/*
	 * Kludge for 5700 Bx bug: a hardware bug (PCIX byte enable?)
	 * can clobber the chip's PCI config-space power control registers,
	 * leaving the card in D3 powersave state.
	 * We do not have memory-mapped registers in this state,
	 * so force device into D0 state before starting initialization.
	 */
	bge_begin(sc, 3000);	/* false in D3, where the registers are off */
	pm_ctl = pci_conf_read(pa->pa_pc, pa->pa_tag, BGE_PCI_PWRMGMT_CMD);
	pm_ctl &= ~(PCI_PWR_D0|PCI_PWR_D1|PCI_PWR_D2|PCI_PWR_D3);
	pm_ctl |= (1 << 8) | PCI_PWR_D0 ; /* D0 state */
	pci_conf_write(pa->pa_pc, pa->pa_tag, BGE_PCI_PWRMGMT_CMD, pm_ctl);
	IOSleep(1);	/* 27 usec is allegedly sufficient */
	if (!bge_begin(sc, 3000)) {
		BGE_SAY(sc, "the card does not answer");
		return (ENXIO);
	}

	/*
	 * Save ASIC rev.
	 */
	sc->bge_chipid =
	     (pci_conf_read(pa->pa_pc, pa->pa_tag, BGE_PCI_MISC_CTL)
	      >> BGE_PCIMISCCTL_ASICREV_SHIFT);

	if (BGE_ASICREV(sc->bge_chipid) == BGE_ASICREV_USE_PRODID_REG)
		sc->bge_chipid = pci_conf_read(pa->pa_pc, pa->pa_tag,
		    BGE_PCI_GEN15_PRODID_ASICREV);

	if (BGE_ASICREV(sc->bge_chipid) != BGE_ASICREV_BCM57765 &&
	    BGE_ASICREV(sc->bge_chipid) != BGE_ASICREV_BCM57766) {
		BGE_SAY(sc, "chip id 0x%x is not a BCM57765/57766", sc->bge_chipid);
		return (ENXIO);
	}

	sc->bge_phy_addr = 1;	/* bge_phy_addr() for these chips */

	/* Save chipset family. */
	sc->bge_flags |= BGE_57765_PLUS;
	sc->bge_flags |= BGE_5717_PLUS | BGE_5755_PLUS | BGE_575X_PLUS |
	    BGE_5705_PLUS | BGE_JUMBO_CAPABLE | BGE_JUMBO_RING |
	    BGE_JUMBO_FRAME;

	sc->bge_rx_std_len = BGE_BUF_SIZE;

	/* Identify the chips that use an CPMU. */
	sc->bge_flags |= BGE_CPMU_PRESENT;

	/*
	 * All controllers except BCM5700 supports tagged status but
	 * we use tagged status only for MSI case on BCM5717. Otherwise
	 * MSI on BCM5717 does not work.
	 */
	if (BGE_IS_5717_PLUS(sc) && sc->bge_flags & BGE_MSI)
		sc->bge_flags |= BGE_TAGGED_STATUS;

	/* Try to reset the chip. */
	bge_sig_pre_reset(sc, BGE_RESET_SHUTDOWN);
	if (bge_reset(sc)) {
		BGE_SAY(sc, "the reset does not end");
		return (ENXIO);
	}

	bge_sig_legacy(sc, BGE_RESET_SHUTDOWN);
	bge_sig_post_reset(sc, BGE_RESET_SHUTDOWN);

	bge_chipinit(sc);

	/*
	 * Get station address from the EEPROM.
	 */
	mac_addr = bge_readmem_ind(sc, 0x0c14);
	if ((mac_addr >> 16) == 0x484b) {
		sc->sc_enaddr[0] = (u_char)(mac_addr >> 8);
		sc->sc_enaddr[1] = (u_char)mac_addr;
		mac_addr = bge_readmem_ind(sc, 0x0c18);
		sc->sc_enaddr[2] = (u_char)(mac_addr >> 24);
		sc->sc_enaddr[3] = (u_char)(mac_addr >> 16);
		sc->sc_enaddr[4] = (u_char)(mac_addr >> 8);
		sc->sc_enaddr[5] = (u_char)mac_addr;
		gotenaddr = 1;
	}
	if (!gotenaddr && (!(sc->bge_flags & BGE_NO_EEPROM))) {
		if (bge_read_eeprom(sc, (char *)sc->sc_enaddr,
		    BGE_EE_MAC_OFFSET + 2, ETHER_ADDR_LEN) == 0)
			gotenaddr = 1;
	}

	if (!gotenaddr) {
		BGE_SAY(sc, "failed to read station address");
		return (ENXIO);
	}

	/* Set default tuneable values. */
	sc->bge_stat_ticks = 1000000;	/* BGE_TICKS_PER_SEC */
	sc->bge_rx_coal_ticks = 150;
	sc->bge_rx_max_coal_bds = 64;
	sc->bge_tx_coal_ticks = 300;
	sc->bge_tx_max_coal_bds = 400;

	/* 5705 limits RX return ring to 512 entries. */
	sc->bge_return_ring_cnt = BGE_RETURN_RING_CNT;

	if (bge_readmem_ind(sc, BGE_SOFTWARE_GENCOMM_SIG) == BGE_MAGIC_NUMBER)
		hwcfg = bge_readmem_ind(sc, BGE_SOFTWARE_GENCOMM_NICCFG);
	else if (!(sc->bge_flags & BGE_NO_EEPROM)) {
		if (bge_read_eeprom(sc, (char *)&hwcfg, BGE_EE_HWCFG_OFFSET,
		    sizeof(hwcfg))) {
			BGE_SAY(sc, "failed to read media type");
			return (ENXIO);
		}
		hwcfg = ntohl(hwcfg);
	}

	if ((hwcfg & BGE_HWCFG_MEDIA) == BGE_MEDIA_FIBER)
		sc->bge_flags |= BGE_FIBER_MII;

	if (BGE_IS_5755_PLUS(sc) && sc->bge_flags & BGE_MSI)
		CSR_WRITE_4(sc, BGE_MSI_MODE, CSR_READ_4(sc, BGE_MSI_MODE) &
		    ~BGE_MSIMODE_ONE_SHOT_DISABLE);

	sc->bge_tx_saved_considx = BGE_TXCONS_UNSET;
	brgphy_attach(sc);

	return (BGE_WAITS(sc) ? 0 : ENXIO);
}

/*
 * Frame reception handling. This is called if there's a frame
 * on the receive return list.
 *
 * Note: we have to be able to handle two possibilities here:
 * 1) the frame is from the jumbo receive ring
 * 2) the frame is from the standard receive ring
 */
static int
bge_rxcsum(struct bge_softc *sc, struct bge_rx_bd *cur_rx)
{
	int csum = 0;

	/* BGE_IS_5717_PLUS */
	if ((cur_rx->bge_flags & BGE_RXBDFLAG_IPV6) == 0) {
		if (cur_rx->bge_flags & BGE_RXBDFLAG_IP_CSUM) {
			csum |= BGE_RXCSUM_IP4;
			if ((cur_rx->bge_error_flag &
			    BGE_RXERRFLAG_IP_CSUM_NOK) == 0)
				csum |= BGE_RXCSUM_IP4_OK;
		}

		if (cur_rx->bge_flags & BGE_RXBDFLAG_TCP_UDP_CSUM) {
			csum |= BGE_RXCSUM_L4_OK;
			if (cur_rx->bge_flags & BGE_RXBDFLAG_TCP_UDP_IS_TCP)
				csum |= BGE_RXCSUM_TCP;
		}
	}
	return (csum);
}

static void
bge_rxeof(struct bge_softc *sc)
{
	uint16_t rx_prod, rx_cons;
	int stdcnt = 0;

	rx_cons = sc->bge_rx_saved_considx;
	rx_prod = sc->bge_status_block->bge_idx[0].bge_rx_prod_idx;

	if (rx_cons == rx_prod ||
	    rx_prod >= sc->bge_return_ring_cnt)	/* no index of ours: the loop below would never meet it */
		return;

	OSSynchronizeIO();

	while (rx_cons != rx_prod) {
		struct bge_rx_bd	*cur_rx;
		u_int32_t		rxidx;
		int			len;

		cur_rx = &sc->bge_rx_return_ring[rx_cons];

		rxidx = cur_rx->bge_idx;
		BGE_INC(rx_cons, sc->bge_return_ring_cnt);

		/* there is no jumbo ring here: whatever the place says, it used up one buffer of the standard ring. bge(4) does
		 * not give one back for a place it can't read, and after 510 of them the chip has none and receives nothing. */
		stdcnt++;

		if ((cur_rx->bge_flags & BGE_RXBDFLAG_JUMBO_RING) || rxidx >= BGE_STD_RX_RING_CNT) {
			sc->sc_ierrors++;
			continue;
		}

		if (cur_rx->bge_flags & BGE_RXBDFLAG_ERROR) {
			sc->sc_ierrors++;
			continue;
		}

		len = cur_rx->bge_len - ETHER_CRC_LEN;
		if (len > 0 && len <= sc->bge_rx_std_len - ETHER_ALIGN)
			sc->sc_input(sc->sc_ctx,
			    sc->bge_rx_buf[rxidx] + ETHER_ALIGN, len,
			    bge_rxcsum(sc, cur_rx));
		else
			sc->sc_ierrors++;
	}

	sc->bge_rx_saved_considx = rx_cons;
	bge_writembx(sc, BGE_MBX_RX_CONS0_LO, sc->bge_rx_saved_considx);

	if (stdcnt)
		bge_fill_rx_ring_std(sc, stdcnt);
}

void
bge_txeof(struct bge_softc *sc)
{
	int freed;
	u_int32_t cons, newcons;

	cons = sc->bge_tx_saved_considx;
	newcons = sc->bge_status_block->bge_idx[0].bge_tx_cons_idx;
	if (cons == newcons || cons == BGE_TXCONS_UNSET)
		return;
	/* outside the ring, or past what was queued: not true; the watchdog resets a chip that stays like this */
	if (newcons >= BGE_TX_RING_CNT || (int)((newcons + BGE_TX_RING_CNT - cons) % BGE_TX_RING_CNT) > sc->bge_txcnt)
		return;

	OSSynchronizeIO();

	freed = 0;
	while (cons != newcons) {
		sc->bge_tx_used[cons] = 0;
		freed++;
		BGE_INC(cons, BGE_TX_RING_CNT);
	}

	sc->bge_txcnt -= freed;

	sc->bge_tx_saved_considx = cons;

	if (sc->sc_txdone)
		sc->sc_txdone(sc->sc_ctx);
}

int
bge_intr(struct bge_softc *sc)
{
	u_int32_t statusword, statustag;

	OSSynchronizeIO();

	statusword = sc->bge_status_block->bge_status;
	statustag = sc->bge_status_block->bge_status_tag << 24;

	if (sc->bge_flags & BGE_TAGGED_STATUS) {
		if (sc->bge_lasttag == statustag &&
		    (CSR_READ_4(sc, BGE_PCI_PCISTATE) &
		     BGE_PCISTATE_INTR_NOT_ACTIVE))
			return (0);
		sc->bge_lasttag = statustag;
	} else {
		if (!(statusword & BGE_STATFLAG_UPDATED) &&
		    (CSR_READ_4(sc, BGE_PCI_PCISTATE) &
		     BGE_PCISTATE_INTR_NOT_ACTIVE))
			return (0);
		/* Ack interrupt and stop others from occurring. */
		bge_writembx(sc, BGE_MBX_IRQ0_LO, 1);
		statustag = 0;
	}

	/* clear status word */
	sc->bge_status_block->bge_status = 0;

	OSSynchronizeIO();

	if (statusword & BGE_STATFLAG_LINKSTATE_CHANGED ||
	    BGE_STS_BIT(sc, BGE_STS_LINK_EVT))
		bge_link_upd(sc);

	/* Re-enable interrupts. */
	bge_writembx(sc, BGE_MBX_IRQ0_LO, statustag);

	if (sc->sc_running) {
		/* Check RX return ring producer/consumer */
		bge_rxeof(sc);

		/* Check TX ring producer/consumer */
		bge_txeof(sc);
	}

	return (1);
}

static void
bge_stats_update_regs(struct bge_softc *sc)
{
	uint32_t collisions, discards, inerrors;

	if (!anaAnswers(&sc->sc_card))	/* all ones are no numbers */
		return;

	collisions = CSR_READ_4(sc, BGE_MAC_STATS +
	    offsetof(struct bge_mac_stats_regs, etherStatsCollisions));

	discards = CSR_READ_4(sc, BGE_RXLP_LOCSTAT_IFIN_DROPS);

	inerrors = CSR_READ_4(sc, BGE_RXLP_LOCSTAT_IFIN_ERRORS);

	sc->sc_collisions += collisions;
	sc->sc_ierrors += discards + inerrors;

	/* read to clear, as bge(4) does for its kstats */
	CSR_READ_4(sc, BGE_MAC_STATS +
	    offsetof(struct bge_mac_stats_regs, ifHCOutUcastPkts));
	CSR_READ_4(sc, BGE_MAC_STATS +
	    offsetof(struct bge_mac_stats_regs, ifHCOutMulticastPkts));
	CSR_READ_4(sc, BGE_MAC_STATS +
	    offsetof(struct bge_mac_stats_regs, ifHCOutBroadcastPkts));
}

void
bge_tick(struct bge_softc *sc)
{
	bge_begin(sc, 200);
	bge_stats_update_regs(sc);

	if (!BGE_STS_BIT(sc, BGE_STS_LINK))
		brgphy_service(sc, MII_TICK);
}

/*
 * Encapsulate the frame AnathemaBGE.cpp copied into the send slot at
 * bge_tx_prodidx + *txinc, one BD per frame (if_bge.c bge_encap).
 */
int
bge_encap(struct bge_softc *sc, int len, int *txinc)
{
	struct bge_tx_bd	*f = NULL;
	u_int32_t		frag, cur;
	u_int16_t		csum_flags = 0;

	cur = frag = (sc->bge_tx_prodidx + *txinc) % BGE_TX_RING_CNT;

	if (len < ETHER_MIN_LEN - ETHER_CRC_LEN) {
		/* bge_cksum_pad: short frames are padded with zeroes */
		bzero(sc->bge_tx_buf[cur] + len,
		    ETHER_MIN_LEN - ETHER_CRC_LEN - len);
		len = ETHER_MIN_LEN - ETHER_CRC_LEN;
	}

	if (sc->bge_flags & BGE_JUMBO_FRAME &&
	    len > ETHER_MAX_LEN)
		csum_flags |= BGE_TXBDFLAG_JUMBO_FRAME;

	f = &sc->bge_tx_ring[frag];
	if (sc->bge_tx_used[frag])
		return (ENOBUFS);
	BGE_HOSTADDR(f->bge_addr, sc->bge_tx_buf_pa[frag]);
	f->bge_len = len;
	f->bge_flags = csum_flags;
	f->bge_vlan_tag = 0;
	cur = frag;
	BGE_INC(frag, BGE_TX_RING_CNT);

	if (frag == sc->bge_tx_saved_considx)
		return (ENOBUFS);

	sc->bge_tx_ring[cur].bge_flags |= BGE_TXBDFLAG_END;
	sc->bge_tx_used[cur] = 1;
	(*txinc)++;

	return (0);
}

/* the tail of if_bge.c bge_start: hand the queued BDs to the chip */
void
bge_tx_commit(struct bge_softc *sc, int txinc)
{
	if (txinc == 0)
		return;
	OSSynchronizeIO();
	sc->bge_tx_prodidx = (sc->bge_tx_prodidx + txinc) %
	    BGE_TX_RING_CNT;
	bge_writembx(sc, BGE_MBX_TX_HOST_PROD0_LO, sc->bge_tx_prodidx);

	sc->bge_txcnt += txinc;
}

/* if_bge.c bge_start's ring-full test */
int
bge_tx_space(struct bge_softc *sc, int txinc)
{
	return (sc->bge_txcnt + txinc + 1 + 16 < BGE_TX_RING_CNT);
}

/* 0: it runs; else it is off, without the right to transfer */
int
bge_init(struct bge_softc *sc)
{
	u_int16_t m[3];
	u_int32_t mode;

	bge_stop(sc, 0);
	sc->sc_waitfails = 0;
	if (!bge_begin(sc, 1700))
		return (-1);
	bge_sig_pre_reset(sc, BGE_RESET_START);
	if (bge_reset(sc))
		return (-1);
	bge_sig_legacy(sc, BGE_RESET_START);
	bge_sig_post_reset(sc, BGE_RESET_START);

	bge_chipinit(sc);

	if (bge_blockinit(sc)) {
		if (sc->sc_busmaster)
			sc->sc_busmaster(sc->sc_ctx, 0);
		return (-1);
	}

	/* Specify MTU. */
	if (BGE_IS_JUMBO_CAPABLE(sc))
		CSR_WRITE_4(sc, BGE_RX_MTU,
			BGE_JUMBO_FRAMELEN + ETHER_VLAN_ENCAP_LEN);
	else
		CSR_WRITE_4(sc, BGE_RX_MTU,
			ETHER_MAX_LEN + ETHER_VLAN_ENCAP_LEN);

	/* Load our MAC address. */
	memcpy(m, sc->sc_enaddr, ETHER_ADDR_LEN);
	CSR_WRITE_4(sc, BGE_MAC_ADDR1_LO, htons(m[0]));
	CSR_WRITE_4(sc, BGE_MAC_ADDR1_HI, (htons(m[1]) << 16) | htons(m[2]));

	/* no hardware VLAN tagging: keep the tags in the frames */
	BGE_SETBIT(sc, BGE_RX_MODE, BGE_RXMODE_RX_KEEP_VLAN_DIAG);

	/* Program promiscuous mode and multicast filters. */
	bge_iff(sc);

	/* Init RX ring. */
	bge_init_rx_ring_std(sc);

	/* Init our RX return ring index */
	sc->bge_rx_saved_considx = 0;

	/* Init TX ring. */
	bge_init_tx_ring(sc);

	/* Enable TX MAC state machine lockup fix. */
	mode = CSR_READ_4(sc, BGE_TX_MODE);
	if (BGE_IS_5755_PLUS(sc))
		mode |= BGE_TXMODE_MBUF_LOCKUP_FIX;

	/* Turn on transmitter */
	CSR_WRITE_4(sc, BGE_TX_MODE, mode | BGE_TXMODE_ENABLE);
	DELAY(100);

	mode = CSR_READ_4(sc, BGE_RX_MODE);
	if (BGE_IS_5755_PLUS(sc))
		mode |= BGE_RXMODE_IPV6_ENABLE;

	/* Turn on receiver */
	CSR_WRITE_4(sc, BGE_RX_MODE, mode | BGE_RXMODE_ENABLE);
	DELAY(10);

	/*
	 * Set the number of good frames to receive after RX MBUF
	 * Low Watermark has been reached.  After the RX MAC receives
	 * this number of frames, it will drop subsequent incoming
	 * frames until the MBUF High Watermark is reached.
	 */
	if (BGE_IS_57765_PLUS(sc))
		CSR_WRITE_4(sc, BGE_MAX_RX_FRAME_LOWAT, 1);
	else
		CSR_WRITE_4(sc, BGE_MAX_RX_FRAME_LOWAT, 2);

	/* Tell firmware we're alive. */
	BGE_SETBIT(sc, BGE_MODE_CTL, BGE_MODECTL_STACKUP);

	/* Enable host interrupts. */
	BGE_SETBIT(sc, BGE_PCI_MISC_CTL, BGE_PCIMISCCTL_CLEAR_INTA);
	BGE_CLRBIT(sc, BGE_PCI_MISC_CTL, BGE_PCIMISCCTL_MASK_PCI_INTR);
	bge_writembx(sc, BGE_MBX_IRQ0_LO, 0);

	bge_ifmedia_upd(sc);

	if (!BGE_WAITS(sc)) {
		bge_stop(sc, 0);
		return (-1);
	}
	sc->sc_running = 1;
	return (0);
}

/*
 * The running chip stands still: set it up again, at once the first time. If that did not help for a minute it stays off,
 * and bge_recover tries again after growing pauses.
 */
void
bge_fault(struct bge_softc *sc)
{
	if (anaTrouble(&sc->sc_card))
		bge_init(sc);
	else
		bge_stop(sc, 0);
}

/*
 * Once a second while the interface is up. 0: nothing new; -1: the card is lost, said for the first time; 1: a minute without
 * trouble; 2: set up again.
 */
int
bge_recover(struct bge_softc *sc)
{
	int first;

	if (sc->sc_running) {
		/* and one whose registers stand still ends no PHY access any more */
		if (bge_begin(sc, 200) && sc->sc_waitfails < BGE_DEAD_WAITS) {
			anaFine(&sc->sc_card);
			if (sc->sc_goneSaid && !sc->sc_card.pause) {
				sc->sc_goneSaid = 0;
				return (1);
			}
			return (0);
		}
		bge_stop(sc, 0);
	} else if (!anaAgain(&sc->sc_card))
		return (0);
	else if (bge_init(sc) == 0)
		return (2);
	anaFailed(&sc->sc_card);
	first = !sc->sc_goneSaid;
	sc->sc_goneSaid = 1;
	return (first ? -1 : 0);
}

/*
 * Set media options.
 */
void
bge_ifmedia_upd(struct bge_softc *sc)
{
	BGE_STS_SETBIT(sc, BGE_STS_LINK_EVT);
	brgphy_reset(sc);
	brgphy_service(sc, MII_MEDIACHG);

	BGE_SETBIT(sc, BGE_HCC_MODE, BGE_HCCMODE_COAL_NOW);
}

static void
bge_stop_block(struct bge_softc *sc, bus_size_t reg, u_int32_t bit)
{
	int i;

	BGE_CLRBIT(sc, reg, bit);

	for (i = 0; i < 1000 && BGE_WAITS(sc); i++) {	/* 100 ms, as in Linux */
		if ((CSR_READ_4(sc, reg) & bit) == 0)
			return;
		delay(100);
	}
}

/*
 * Stop the adapter and free any mbufs allocated to the
 * RX and TX lists.
 */
void
bge_stop(struct bge_softc *sc, int softonly)
{
	sc->sc_running = 0;

	/* a card that is gone has no registers to write */
	if (!bge_begin(sc, 200) && !softonly) {
		if (sc->sc_busmaster)
			sc->sc_busmaster(sc->sc_ctx, 0);
	} else if (!softonly) {
		bge_sig_pre_reset(sc, BGE_RESET_SHUTDOWN);

		/*
		 * Disable all of the receiver blocks
		 */
		bge_stop_block(sc, BGE_RX_MODE, BGE_RXMODE_ENABLE);
		bge_stop_block(sc, BGE_RBDI_MODE, BGE_RBDIMODE_ENABLE);
		bge_stop_block(sc, BGE_RXLP_MODE, BGE_RXLPMODE_ENABLE);
		bge_stop_block(sc, BGE_RDBDI_MODE, BGE_RBDIMODE_ENABLE);
		bge_stop_block(sc, BGE_RDC_MODE, BGE_RDCMODE_ENABLE);
		bge_stop_block(sc, BGE_RBDC_MODE, BGE_RBDCMODE_ENABLE);

		/*
		 * Disable all of the transmit blocks
		 */
		bge_stop_block(sc, BGE_SRS_MODE, BGE_SRSMODE_ENABLE);
		bge_stop_block(sc, BGE_SBDI_MODE, BGE_SBDIMODE_ENABLE);
		bge_stop_block(sc, BGE_SDI_MODE, BGE_SDIMODE_ENABLE);
		bge_stop_block(sc, BGE_RDMA_MODE, BGE_RDMAMODE_ENABLE);
		bge_stop_block(sc, BGE_SDC_MODE, BGE_SDCMODE_ENABLE);
		bge_stop_block(sc, BGE_SBDC_MODE, BGE_SBDCMODE_ENABLE);

		/*
		 * Shut down all of the memory managers and related
		 * state machines.
		 */
		bge_stop_block(sc, BGE_HCC_MODE, BGE_HCCMODE_ENABLE);
		bge_stop_block(sc, BGE_WDMA_MODE, BGE_WDMAMODE_ENABLE);

		CSR_WRITE_4(sc, BGE_FTQ_RESET, 0xFFFFFFFF);
		CSR_WRITE_4(sc, BGE_FTQ_RESET, 0);

		bge_begin(sc, 600);	/* also when a block did not stop: the reset ends its transfers */
		bge_reset(sc);
		if (sc->sc_busmaster)
			sc->sc_busmaster(sc->sc_ctx, 0);
		bge_sig_legacy(sc, BGE_RESET_SHUTDOWN);
		bge_sig_post_reset(sc, BGE_RESET_SHUTDOWN);

		/*
		 * Tell firmware we're shutting down.
		 */
		BGE_CLRBIT(sc, BGE_MODE_CTL, BGE_MODECTL_STACKUP);
	}

	/* Free the RX lists. */
	bge_free_rx_ring_std(sc);

	/* Free TX buffers. */
	bge_free_tx_ring(sc);

	/*
	 * Isolate/power down the PHY, but leave the media selection
	 * unchanged so that things will be put back to normal when
	 * we bring the interface back up.
	 */
	brgphy_reset(sc);

	sc->bge_tx_saved_considx = BGE_TXCONS_UNSET;

	if (!softonly) {
		/* Clear MAC's link state (PHY may still have link UP). */
		BGE_STS_CLRBIT(sc, BGE_STS_LINK);
		if (sc->sc_linkchg)
			sc->sc_linkchg(sc->sc_ctx);
	}
}

/* if_bge.c bge_link_upd, the copper path without PHY auto-polling */
void
bge_link_upd(struct bge_softc *sc)
{
	BGE_STS_CLRBIT(sc, BGE_STS_LINK_EVT);

	brgphy_service(sc, MII_POLLSTAT);

	/* Clear the attention */
	CSR_WRITE_4(sc, BGE_MAC_STS, BGE_MACSTAT_SYNC_CHANGED|
	    BGE_MACSTAT_CFG_CHANGED|BGE_MACSTAT_MI_COMPLETE|
	    BGE_MACSTAT_LINK_CHANGED);
}
