/*	$OpenBSD: re.c,v 1.224 2026/08/05 08:05:43 bluhm Exp $	*/
/*	$FreeBSD: if_re.c,v 1.31 2004/09/04 07:54:05 ru Exp $	*/
/*
 * Copyright (c) 1997, 1998-2003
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
 */

/*
 * Realtek 8139C+/8169/8169S/8110S PCI NIC driver
 *
 * Written by Bill Paul <wpaul@windriver.com>
 * Senior Networking Software Engineer
 * Wind River Systems
 */

/*
 * AnathemaRE: OpenBSD's sys/dev/ic/re.c at the revision above, ported to
 * macOS 27's kernel. The hardware handling (revision table and flags, reset,
 * init, stop, filters, interrupt moderation, descriptor handling, PHY access,
 * the tally counter dump) follows re.c function by function. What changed:
 *  - mbufs and bus_dma maps: every ring slot owns a fixed 2 KB DMA buffer;
 *    frames are copied into it for transmit (by the IOKit side) and out of it
 *    on receive (sc_input). One descriptor per frame, plus re(4)'s pad
 *    descriptor on chips without RL_FLAG_AUTOPAD.
 *  - ifnet/ifqueue/kstat/timeout calls become fields and callbacks in
 *    struct rl_softc that AnathemaRE.cpp services; locking is IOKit's work
 *    loop, so the spl/barrier calls are gone.
 *  - no hardware VLAN tagging and no wake-on-LAN (macOS side does not ask).
 *  - the 8139C+ branches stay out (AnathemaRE does not match 8139 parts).
 */

#include <IOKit/IOLib.h>
#include <libkern/OSByteOrder.h>
#include <string.h>
#include "re_var.h"

/* Realtek's FIFO settings for one chip version, see re_fifo_setup */
struct re_eri { uint16_t reg; uint32_t clear, set; };	/* clear 0xffffffff: the whole register is written */
struct re_fifo {
	uint32_t	rev;		/* TXCFG, with the chip's own revision */
	uint32_t	rxcfg;
	uint8_t		tdfnr;		/* descriptors fetched at once */
	uint8_t		mtps;		/* largest frame to send, in 128 bytes */
	const struct re_eri *eri;	/* when to fetch and to store, levels for pause frames */
};

#define htole32(x)	OSSwapHostToLittleInt32(x)
#define letoh32(x)	OSSwapLittleToHostInt32(x)
#define swap32(x)	OSSwapInt32(x)
#define RE_LOG(sc, fmt, ...) IOLog("%s: " fmt "\n", (sc)->sc_name, ##__VA_ARGS__)

#define RL_NEXT_TX_DESC(sc, x)	(((x) + 1) % (sc)->rl_tx_desc_cnt)
#define RL_NEXT_RX_DESC(sc, x)	(((x) + 1) % (sc)->rl_rx_desc_cnt)

/*
 * AnathemaRE: the EEPROM's pins, always written as a whole. re(4) reads the register back and changes one bit: a wrong
 * answer while the read command is clocked in turned it into an erase, a write or the unlock of the user's EEPROM.
 */
#define EE_PINS(x)	CSR_WRITE_1(sc, RL_EECMD, RL_EEMODE_PROGRAM | (x))

#define RL_FRAMELEN(mtu)				\
	(mtu + ETHER_HDR_LEN + ETHER_CRC_LEN +		\
		ETHER_VLAN_ENCAP_LEN)

static void	re_eeprom_putbyte(struct rl_softc *, int);
static void	re_eeprom_getword(struct rl_softc *, int, u_int16_t *);
static void	re_read_eeprom(struct rl_softc *, uint8_t *, int, int);
static void	re_newbuf(struct rl_softc *, int);
static void	re_rx_list_init(struct rl_softc *);
static void	re_tx_list_init(struct rl_softc *);
static void	re_set_jumbo(struct rl_softc *);
static const struct re_fifo *re_fifo_find(uint32_t);
static void	re_fifo_setup(struct rl_softc *);
static void	re_setup_hw_im(struct rl_softc *);
static void	re_setup_sim_im(struct rl_softc *);
static void	re_disable_hw_im(struct rl_softc *);
static void	re_disable_sim_im(struct rl_softc *);
static void	re_config_imtype(struct rl_softc *, int);

static const struct re_revision {
	u_int32_t		re_chipid;
	const char		*re_name;
} re_revisions[] = {
	{ RL_HWREV_8100,	"RTL8100" },
	{ RL_HWREV_8100E,	"RTL8100E" },
	{ RL_HWREV_8100E_SPIN2, "RTL8100E 2" },
	{ RL_HWREV_8101,	"RTL8101" },
	{ RL_HWREV_8101E,	"RTL8101E" },
	{ RL_HWREV_8102E,	"RTL8102E" },
	{ RL_HWREV_8106E,	"RTL8106E" },
	{ RL_HWREV_8401E,	"RTL8401E" },
	{ RL_HWREV_8402,	"RTL8402" },
	{ RL_HWREV_8411,	"RTL8411" },
	{ RL_HWREV_8411B,	"RTL8411B" },
	{ RL_HWREV_8102EL,	"RTL8102EL" },
	{ RL_HWREV_8102EL_SPIN1, "RTL8102EL 1" },
	{ RL_HWREV_8103E,       "RTL8103E" },
	{ RL_HWREV_8110S,	"RTL8110S" },
	{ RL_HWREV_8139CPLUS,	"RTL8139C+" },
	{ RL_HWREV_8168B_SPIN1,	"RTL8168 1" },
	{ RL_HWREV_8168B_SPIN2,	"RTL8168 2" },
	{ RL_HWREV_8168B_SPIN3,	"RTL8168 3" },
	{ RL_HWREV_8168C,	"RTL8168C/8111C" },
	{ RL_HWREV_8168C_SPIN2,	"RTL8168C/8111C" },
	{ RL_HWREV_8168CP,	"RTL8168CP/8111CP" },
	{ RL_HWREV_8168F,	"RTL8168F/8111F" },
	{ RL_HWREV_8168G,	"RTL8168G/8111G" },
	{ RL_HWREV_8168GU,	"RTL8168GU/8111GU" },
	{ RL_HWREV_8168H,	"RTL8168H/8111H" },
	{ RL_HWREV_8105E,	"RTL8105E" },
	{ RL_HWREV_8105E_SPIN1,	"RTL8105E" },
	{ RL_HWREV_8168D,	"RTL8168D/8111D" },
	{ RL_HWREV_8168DP,      "RTL8168DP/8111DP" },
	{ RL_HWREV_8168E,       "RTL8168E/8111E" },
	{ RL_HWREV_8168E_VL,	"RTL8168E/8111E-VL" },
	{ RL_HWREV_8168EP,	"RTL8168EP/8111EP" },
	{ RL_HWREV_8168FP,	"RTL8168FP/8111FP" },
	{ RL_HWREV_8169,	"RTL8169" },
	{ RL_HWREV_8169_8110SB,	"RTL8169/8110SB" },
	{ RL_HWREV_8169_8110SBL, "RTL8169SBL" },
	{ RL_HWREV_8169_8110SCd, "RTL8169/8110SCd" },
	{ RL_HWREV_8169_8110SCe, "RTL8169/8110SCe" },
	{ RL_HWREV_8169S,	"RTL8169S" },

	{ 0, NULL }
};

static inline void
re_set_bufaddr(struct rl_desc *d, uint64_t addr)
{
	d->rl_bufaddr_lo = htole32((uint32_t)addr);
	d->rl_bufaddr_hi = htole32(addr >> 32);
}

/* Big-endian Ethernet CRC-32 (OpenBSD: ether_crc32_be in net/if_ethersubr.c). */
static uint32_t
ether_crc32_be(const uint8_t *buf, size_t len)
{
	uint32_t crc = 0xffffffff;
	size_t i;
	int bit;

	for (i = 0; i < len; i++) {
		for (bit = 0; bit < 8; bit++) {
			uint32_t carry = ((crc >> 31) ^ (buf[i] >> bit)) & 1;

			crc <<= 1;
			if (carry)
				crc ^= 0x04c11db7;
		}
	}
	return (crc);
}

/*
 * Send a read command and address to the EEPROM, check for ACK.
 */
static void
re_eeprom_putbyte(struct rl_softc *sc, int addr)
{
	int	d, i, in;

	d = addr | (RL_9346_READ << sc->rl_eewidth);

	/*
	 * Feed in each bit and strobe the clock.
	 */

	for (i = 1 << (sc->rl_eewidth + 3); i; i >>= 1) {
		in = RL_EE_SEL | ((d & i) ? RL_EE_DATAIN : 0);
		EE_PINS(in);
		DELAY(100);
		EE_PINS(in | RL_EE_CLK);
		DELAY(150);
		EE_PINS(in);
		DELAY(100);
	}
}

/*
 * Read a word of data stored in the EEPROM at address 'addr.'
 */
static void
re_eeprom_getword(struct rl_softc *sc, int addr, u_int16_t *dest)
{
	int		i;
	u_int16_t	word = 0;

	/*
	 * Send address of word we want to read.
	 */
	re_eeprom_putbyte(sc, addr);

	/*
	 * Start reading bits from EEPROM.
	 */
	for (i = 0x8000; i; i >>= 1) {
		EE_PINS(RL_EE_SEL | RL_EE_CLK);
		DELAY(100);
		if (CSR_READ_1(sc, RL_EECMD) & RL_EE_DATAOUT)
			word |= i;
		EE_PINS(RL_EE_SEL);
		DELAY(100);
	}

	*dest = word;
}

/*
 * Read a sequence of words from the EEPROM.
 */
static void
re_read_eeprom(struct rl_softc *sc, uint8_t *dest, int off, int cnt)
{
	int		i;
	u_int16_t	word = 0;

	EE_PINS(0);

	DELAY(100);

	for (i = 0; i < cnt; i++) {
		EE_PINS(RL_EE_SEL);
		re_eeprom_getword(sc, off + i, &word);
		EE_PINS(0);
		memcpy(dest + (i * 2), &word, sizeof(word));
	}

	CSR_WRITE_1(sc, RL_EECMD, RL_EEMODE_OFF);
}

int
re_gmii_readreg(struct rl_softc *sc, int phy, int reg)
{
	u_int32_t	rval;
	int		i;

	if (phy != 7)
		return (0);

	/* Let the rgephy driver read the GMEDIASTAT register */

	if (reg == RL_GMEDIASTAT) {
		rval = CSR_READ_1(sc, RL_GMEDIASTAT);
		return (rval == 0xff ? 0 : rval);	/* a card that is gone has no link */
	}
	if (sc->sc_waitfails >= RE_DEAD_WAITS)
		return (0);

	CSR_WRITE_4(sc, RL_PHYAR, reg << 16);

	for (i = 0; i < RL_PHY_TIMEOUT; i++) {
		rval = CSR_READ_4(sc, RL_PHYAR);
		if (rval & RL_PHYAR_BUSY)
			break;
		DELAY(25);
	}

	if (i == RL_PHY_TIMEOUT) {
		if (sc->sc_waitfails++ == 0 && !sc->sc_goneSaid)
			RE_LOG(sc, "PHY read failed");
		return (0);
	}

	DELAY(20);

	return (rval & RL_PHYAR_PHYDATA);
}

void
re_gmii_writereg(struct rl_softc *sc, int phy, int reg, int data)
{
	u_int32_t	rval;
	int		i;

	if (sc->sc_waitfails >= RE_DEAD_WAITS)
		return;
	CSR_WRITE_4(sc, RL_PHYAR, (reg << 16) |
	    (data & RL_PHYAR_PHYDATA) | RL_PHYAR_BUSY);

	for (i = 0; i < RL_PHY_TIMEOUT; i++) {
		rval = CSR_READ_4(sc, RL_PHYAR);
		if (!(rval & RL_PHYAR_BUSY))
			break;
		DELAY(25);
	}

	if (i == RL_PHY_TIMEOUT && sc->sc_waitfails++ == 0 && !sc->sc_goneSaid)
		RE_LOG(sc, "PHY write failed");

	DELAY(20);
}

void
re_miibus_statchg(struct rl_softc *sc)
{
	if (!sc->sc_running)
		return;

	sc->rl_flags &= ~RL_FLAG_LINK;
	if (sc->mii_active && sc->mii_valid) {
		switch (sc->mii_media_active) {
		case RE_MEDIA_10:
		case RE_MEDIA_100:
			sc->rl_flags |= RL_FLAG_LINK;
			break;
		case RE_MEDIA_1000:
			if ((sc->rl_flags & RL_FLAG_FASTETHER) != 0)
				break;
			sc->rl_flags |= RL_FLAG_LINK;
			break;
		default:
			break;
		}
	}

	/*
	 * Realtek controllers do not provide an interface to
	 * Tx/Rx MACs for resolved speed, duplex and flow-control
	 * parameters.
	 */
}

void
re_iff(struct rl_softc *sc)
{
	int			h = 0;
	u_int32_t		hashes[2];
	u_int32_t		rxfilt;
	u_int32_t		i;

	rxfilt = CSR_READ_4(sc, RL_RXCFG);
	rxfilt &= ~(RL_RXCFG_RX_ALLPHYS | RL_RXCFG_RX_BROAD |
	    RL_RXCFG_RX_INDIV | RL_RXCFG_RX_MULTI);

	/*
	 * Always accept frames destined to our station address.
	 * Always accept broadcast frames.
	 */
	rxfilt |= RL_RXCFG_RX_INDIV | RL_RXCFG_RX_BROAD;

	/* OpenBSD: ac_multirangecnt; here a list longer than we keep */
	if (sc->sc_promisc || sc->sc_allmulti) {
		rxfilt |= RL_RXCFG_RX_MULTI;
		if (sc->sc_promisc)
			rxfilt |= RL_RXCFG_RX_ALLPHYS;
		hashes[0] = hashes[1] = 0xFFFFFFFF;
	} else {
		rxfilt |= RL_RXCFG_RX_MULTI;
		/* Program new filter. */
		hashes[0] = hashes[1] = 0;

		for (i = 0; i < sc->sc_mcast_cnt; i++) {
			h = ether_crc32_be(sc->sc_mcast[i],
			    ETHER_ADDR_LEN) >> 26;

			if (h < 32)
				hashes[0] |= (1 << h);
			else
				hashes[1] |= (1 << (h - 32));
		}
	}

	/*
	 * For some unfathomable reason, Realtek decided to reverse
	 * the order of the multicast hash registers in the PCI Express
	 * parts. This means we have to write the hash pattern in reverse
	 * order for those devices.
	 */
	if (sc->rl_flags & RL_FLAG_PCIE) {
		CSR_WRITE_4(sc, RL_MAR0, swap32(hashes[1]));
		CSR_WRITE_4(sc, RL_MAR4, swap32(hashes[0]));
	} else {
		CSR_WRITE_4(sc, RL_MAR0, hashes[0]);
		CSR_WRITE_4(sc, RL_MAR4, hashes[1]);
	}

	CSR_WRITE_4(sc, RL_RXCFG, rxfilt);
}

/* the card no longer answers: every register reads as ones; or it answers for no chip we know (all zeros, after a loss of
 * power or behind a sick bridge): changing single bits of such registers would write the nonsense back. Read twice, so that
 * one bad read does not stop a card that works. */
int
re_gone(struct rl_softc *sc)
{
	uint32_t v = 0;
	int i;

	for (i = 0; i < 2; i++) {
		v = CSR_READ_4(sc, RL_TXCFG);
		if (v != 0xffffffff && (!sc->sc_hwrev ||
		    (v & RL_TXCFG_HWREV) == sc->sc_hwrev))
			return (0);
	}
	return (1);
}

void
re_reset(struct rl_softc *sc)
{
	int	i;

	CSR_WRITE_1(sc, RL_COMMAND, RL_CMD_RESET);

	for (i = 0; i < RL_TIMEOUT; i++) {
		DELAY(10);
		if (!(CSR_READ_1(sc, RL_COMMAND) & RL_CMD_RESET))
			break;
	}
	if (i == RL_TIMEOUT && !re_gone(sc) && !sc->sc_goneSaid)
		RE_LOG(sc, "reset never completed!");

	if (sc->rl_flags & RL_FLAG_MACRESET)
		CSR_WRITE_1(sc, RL_LDPS, 1);
}

/*
 * Load the addresses of the RX and TX lists into the chip.
 */
static void
re_load_rings(struct rl_softc *sc)
{
	CSR_WRITE_4(sc, RL_RXLIST_ADDR_HI, RL_ADDR_HI(sc->rl_rx_list_pa));
	CSR_WRITE_4(sc, RL_RXLIST_ADDR_LO, RL_ADDR_LO(sc->rl_rx_list_pa));

	CSR_WRITE_4(sc, RL_TXLIST_ADDR_HI, RL_ADDR_HI(sc->rl_tx_list_pa));
	CSR_WRITE_4(sc, RL_TXLIST_ADDR_LO, RL_ADDR_LO(sc->rl_tx_list_pa));
}

/*
 * AnathemaRE: only the old kinds, by their PCI id, may have their address read from the EEPROM. The 8168/8111 family
 * (Killer's E2500 and E2600 too) has it in its registers, whatever the revision says.
 */
static bool
re_may_use_eeprom(struct rl_softc *sc)
{
	return (sc->sc_product != RT_DEVICEID_8168 && sc->sc_product != 0x8161 &&
	    sc->sc_product != 0x2502 && sc->sc_product != 0x2600 && sc->sc_product != 0xffff);
}

/*
 * AnathemaRE: TXCFG with the chip's revision; false: not a card to touch (all ones, all zeros, never the same twice).
 * 0 is the first 8169's revision and all ones look like an 8169SBL's, so a card that is not there is told by the whole word.
 * A revision we don't know has to stand still for five reads. On the 8168/8111 family it is taken, as re(4) does: a newer
 * chip may work. On the old kinds it would lead to the EEPROM of a chip nobody knows: refused.
 */
static bool
re_read_revision(struct rl_softc *sc, uint32_t *txcfg)
{
	const struct re_revision *rr;
	uint32_t	v, last = 0xffffffff;
	int		i, same = 0;

	for (i = 0; i < 20; i++, last = v) {
		v = CSR_READ_4(sc, RL_TXCFG);
		if (i > 0)
			DELAY(100);
		same = v == last ? same + 1 : 1;
		if (same < 2 || v == 0xffffffff)
			continue;
		if (v == 0 && (!re_may_use_eeprom(sc) || CSR_READ_4(sc, RL_IDR0) == 0))
			continue;
		for (rr = re_revisions; rr->re_name != NULL; rr++)
			if ((rr->re_chipid & RL_TXCFG_HWREV) == (v & RL_TXCFG_HWREV))
				break;
		if (rr->re_name != NULL || (same >= 5 && !re_may_use_eeprom(sc))) {
			*txcfg = v;
			return (true);
		}
	}
	*txcfg = v;
	return (false);
}

/*
 * AnathemaRE: the station address of an 8168/8111 for which re(4) asks the EEPROM (8168B, unknown revisions), from the
 * registers the chip fills itself. The same valid address twice in a row, within 200 ms; false: it has none.
 */
static bool
re_read_idr(struct rl_softc *sc, u_char *eaddr)
{
	u_char	last[ETHER_ADDR_LEN] = { 0 };
	int	i, n, any;

	for (n = 0; n < 20; n++) {
		if (n > 1)
			DELAY(10000);
		any = 0;
		for (i = 0; i < ETHER_ADDR_LEN; i++) {
			eaddr[i] = CSR_READ_1(sc, RL_IDR0 + i);
			any |= eaddr[i];
		}
		if (any != 0 && !(eaddr[0] & 1) &&	/* the group bit: all ones have it too */
		    memcmp(eaddr, last, ETHER_ADDR_LEN) == 0)
			return (true);
		memcpy(last, eaddr, ETHER_ADDR_LEN);
	}
	return (false);
}

/*
 * Attach the interface: identify the chip and set its flags, reset it, read
 * the station address and wake the PHY. The DMA memory, the interrupt and the
 * network interface are the IOKit side's (AnathemaRE.cpp); it calls this with
 * sc_product, rl_flags (RL_FLAG_PCIE, RL_FLAG_MSI) and rl_regs filled in.
 */
int
re_attach(struct rl_softc *sc)
{
	u_char		eaddr[ETHER_ADDR_LEN];
	u_int16_t	as[ETHER_ADDR_LEN / 2];
	u_int16_t	re_did = 0;
	int		i;
	const struct re_revision *rr;
	const char	*re_name = NULL;

	uint32_t txcfg;
	if (!re_read_revision(sc, &txcfg)) {
		RE_LOG(sc, "%04x: chip revision 0x%08x is not one this driver can use, the card is left alone", sc->sc_product, txcfg);
		return (-1);
	}
	sc->sc_hwrev = txcfg & RL_TXCFG_HWREV;
	sc->sc_fifo = re_fifo_find(txcfg);

	switch (sc->sc_hwrev) {
	case RL_HWREV_8139CPLUS:
		sc->rl_flags |= RL_FLAG_FASTETHER | RL_FLAG_AUTOPAD;
		sc->rl_max_mtu = RL_MTU;
		break;
	case RL_HWREV_8100E:
	case RL_HWREV_8100E_SPIN2:
	case RL_HWREV_8101E:
		sc->rl_flags |= RL_FLAG_PHYWAKE | RL_FLAG_FASTETHER;
		sc->rl_max_mtu = RL_MTU;
		break;
	case RL_HWREV_8103E:
		sc->rl_flags |= RL_FLAG_MACSLEEP;
		/* FALLTHROUGH */
	case RL_HWREV_8102E:
	case RL_HWREV_8102EL:
	case RL_HWREV_8102EL_SPIN1:
		sc->rl_flags |= RL_FLAG_PHYWAKE | RL_FLAG_PAR |
		    RL_FLAG_DESCV2 | RL_FLAG_MACSTAT | RL_FLAG_FASTETHER |
		    RL_FLAG_CMDSTOP | RL_FLAG_AUTOPAD;
		sc->rl_max_mtu = RL_MTU;
		break;
	case RL_HWREV_8401E:
	case RL_HWREV_8105E:
	case RL_HWREV_8105E_SPIN1:
	case RL_HWREV_8106E:
		sc->rl_flags |= RL_FLAG_PHYWAKE | RL_FLAG_PHYWAKE_PM |
		    RL_FLAG_PAR | RL_FLAG_DESCV2 | RL_FLAG_MACSTAT |
		    RL_FLAG_FASTETHER | RL_FLAG_CMDSTOP | RL_FLAG_AUTOPAD;
		sc->rl_max_mtu = RL_MTU;
		break;
	case RL_HWREV_8402:
		sc->rl_flags |= RL_FLAG_PHYWAKE | RL_FLAG_PHYWAKE_PM |
		    RL_FLAG_PAR | RL_FLAG_DESCV2 | RL_FLAG_MACSTAT |
		    RL_FLAG_FASTETHER | RL_FLAG_CMDSTOP | RL_FLAG_AUTOPAD |
		    RL_FLAG_CMDSTOP_WAIT_TXQ;
		sc->rl_max_mtu = RL_MTU;
		break;
	case RL_HWREV_8168B_SPIN1:
	case RL_HWREV_8168B_SPIN2:
		sc->rl_flags |= RL_FLAG_WOLRXENB;
		/* FALLTHROUGH */
	case RL_HWREV_8168B_SPIN3:
		sc->rl_flags |= RL_FLAG_PHYWAKE | RL_FLAG_MACSTAT;
		sc->rl_max_mtu = RL_MTU;
		break;
	case RL_HWREV_8168C_SPIN2:
		sc->rl_flags |= RL_FLAG_MACSLEEP;
		/* FALLTHROUGH */
	case RL_HWREV_8168C:
	case RL_HWREV_8168CP:
		sc->rl_flags |= RL_FLAG_PHYWAKE | RL_FLAG_PAR |
		    RL_FLAG_DESCV2 | RL_FLAG_MACSTAT | RL_FLAG_CMDSTOP |
		    RL_FLAG_AUTOPAD | RL_FLAG_JUMBOV2 | RL_FLAG_WOL_MANLINK;
		sc->rl_max_mtu = RL_JUMBO_MTU_6K;
		break;
	case RL_HWREV_8168D:
		sc->rl_flags |= RL_FLAG_PHYWAKE | RL_FLAG_PHYWAKE_PM |
		    RL_FLAG_PAR | RL_FLAG_DESCV2 | RL_FLAG_MACSTAT |
		    RL_FLAG_CMDSTOP | RL_FLAG_AUTOPAD | RL_FLAG_JUMBOV2 |
		    RL_FLAG_WOL_MANLINK;
		sc->rl_max_mtu = RL_JUMBO_MTU_9K;
		break;
	case RL_HWREV_8168DP:
		sc->rl_flags |= RL_FLAG_PHYWAKE | RL_FLAG_PAR |
		    RL_FLAG_DESCV2 | RL_FLAG_MACSTAT | RL_FLAG_AUTOPAD |
		    RL_FLAG_JUMBOV2 | RL_FLAG_WAIT_TXPOLL | RL_FLAG_WOL_MANLINK;
		sc->rl_max_mtu = RL_JUMBO_MTU_9K;
		break;
	case RL_HWREV_8168E:
		sc->rl_flags |= RL_FLAG_PHYWAKE | RL_FLAG_PHYWAKE_PM |
		    RL_FLAG_PAR | RL_FLAG_DESCV2 | RL_FLAG_MACSTAT |
		    RL_FLAG_CMDSTOP | RL_FLAG_AUTOPAD | RL_FLAG_JUMBOV2 |
		    RL_FLAG_WOL_MANLINK;
		sc->rl_max_mtu = RL_JUMBO_MTU_9K;
		break;
	case RL_HWREV_8168E_VL:
		sc->rl_flags |= RL_FLAG_EARLYOFF | RL_FLAG_PHYWAKE | RL_FLAG_PAR |
		    RL_FLAG_DESCV2 | RL_FLAG_MACSTAT | RL_FLAG_CMDSTOP |
		    RL_FLAG_AUTOPAD | RL_FLAG_JUMBOV2 | RL_FLAG_CMDSTOP_WAIT_TXQ |
		    RL_FLAG_WOL_MANLINK;
		sc->rl_max_mtu = RL_JUMBO_MTU_6K;
		break;
	case RL_HWREV_8168F:
		sc->rl_flags |= RL_FLAG_EARLYOFF;
		/* FALLTHROUGH */
	case RL_HWREV_8411:
		sc->rl_flags |= RL_FLAG_PHYWAKE | RL_FLAG_PAR |
		    RL_FLAG_DESCV2 | RL_FLAG_MACSTAT | RL_FLAG_CMDSTOP |
		    RL_FLAG_AUTOPAD | RL_FLAG_JUMBOV2 | RL_FLAG_CMDSTOP_WAIT_TXQ |
		    RL_FLAG_WOL_MANLINK;
		sc->rl_max_mtu = RL_JUMBO_MTU_9K;
		break;
	case RL_HWREV_8168EP:
	case RL_HWREV_8168FP:
	case RL_HWREV_8168G:
	case RL_HWREV_8168GU:
	case RL_HWREV_8168H:
	case RL_HWREV_8411B:
		if (sc->sc_product == RT_DEVICEID_8101E) {
			/* RTL8106EUS */
			sc->rl_flags |= RL_FLAG_FASTETHER;
			sc->rl_max_mtu = RL_MTU;
		} else {
			sc->rl_flags |= RL_FLAG_JUMBOV2 | RL_FLAG_WOL_MANLINK;
			sc->rl_max_mtu = RL_JUMBO_MTU_9K;
		}

		sc->rl_flags |= RL_FLAG_PHYWAKE | RL_FLAG_PAR |
		    RL_FLAG_DESCV2 | RL_FLAG_MACSTAT | RL_FLAG_CMDSTOP |
		    RL_FLAG_AUTOPAD | RL_FLAG_CMDSTOP_WAIT_TXQ |
		    RL_FLAG_EARLYOFFV2 | RL_FLAG_RXDV_GATED;
		break;
	case RL_HWREV_8169_8110SB:
	case RL_HWREV_8169_8110SBL:
	case RL_HWREV_8169_8110SCd:
	case RL_HWREV_8169_8110SCe:
		sc->rl_flags |= RL_FLAG_PHYWAKE;
		/* FALLTHROUGH */
	case RL_HWREV_8169:
	case RL_HWREV_8169S:
	case RL_HWREV_8110S:
		sc->rl_flags |= RL_FLAG_MACRESET;
		sc->rl_max_mtu = RL_JUMBO_MTU_7K;
		break;
	default:
		break;
	}

	if (sc->sc_hwrev == RL_HWREV_8139CPLUS) {
		sc->rl_cfg0 = RL_8139_CFG0;
		sc->rl_cfg1 = RL_8139_CFG1;
		sc->rl_cfg2 = 0;
		sc->rl_cfg3 = RL_8139_CFG3;
		sc->rl_cfg4 = RL_8139_CFG4;
		sc->rl_cfg5 = RL_8139_CFG5;
	} else {
		sc->rl_cfg0 = RL_CFG0;
		sc->rl_cfg1 = RL_CFG1;
		sc->rl_cfg2 = RL_CFG2;
		sc->rl_cfg3 = RL_CFG3;
		sc->rl_cfg4 = RL_CFG4;
		sc->rl_cfg5 = RL_CFG5;
	}

	/*
	 * Reset the adapter, then our (empty) rings in place of whatever addresses the last owner left: from here on it does
	 * no harm if somebody else lets the chip transfer (macOS does while the interrupt is registered).
	 */
	re_begin(sc, 1000);
	re_reset(sc);
	re_load_rings(sc);

	sc->rl_tx_time = 5;		/* 125us */
	sc->rl_rx_time = 2;		/* 50us */
	if (sc->rl_flags & RL_FLAG_PCIE)
		sc->rl_sim_time = 75;	/* 75us */
	else
		sc->rl_sim_time = 125;	/* 125us */
	sc->rl_imtype = RL_IMTYPE_SIM;	/* simulated interrupt moderation */

	if (sc->sc_hwrev == RL_HWREV_8139CPLUS)
		sc->rl_bus_speed = 33; /* XXX */
	else if (sc->rl_flags & RL_FLAG_PCIE)
		sc->rl_bus_speed = 125;
	else {
		u_int8_t cfg2;

		cfg2 = CSR_READ_1(sc, sc->rl_cfg2);
		switch (cfg2 & RL_CFG2_PCI_MASK) {
		case RL_CFG2_PCI_33MHZ:
			sc->rl_bus_speed = 33;
			break;
		case RL_CFG2_PCI_66MHZ:
			sc->rl_bus_speed = 66;
			break;
		default:
			RE_LOG(sc, "unknown bus speed, assume 33MHz");
			sc->rl_bus_speed = 33;
			break;
		}

		if (cfg2 & RL_CFG2_PCI_64BIT)
			sc->rl_flags |= RL_FLAG_PCI64;
	}

	re_config_imtype(sc, sc->rl_imtype);

	if (!(sc->rl_flags & RL_FLAG_PAR) && !re_may_use_eeprom(sc)) {
		if (!re_read_idr(sc, eaddr)) {
			RE_LOG(sc, "%04x: no valid address in the card's registers (%02x:%02x:%02x:%02x:%02x:%02x), it is not started",
			    sc->sc_product, eaddr[0], eaddr[1], eaddr[2], eaddr[3], eaddr[4], eaddr[5]);
			return (-1);
		}
	} else if (sc->rl_flags & RL_FLAG_PAR) {
		/*
		 * XXX Should have a better way to extract station
		 * address from EEPROM.
		 */
		for (i = 0; i < ETHER_ADDR_LEN; i++)
			eaddr[i] = CSR_READ_1(sc, RL_IDR0 + i);
	} else {
		sc->rl_eewidth = RL_9356_ADDR_LEN;
		re_read_eeprom(sc, (uint8_t *)&re_did, 0, 1);
		if (re_did != 0x8129)
			sc->rl_eewidth = RL_9346_ADDR_LEN;

		/*
		 * Get station address from the EEPROM.
		 */
		re_read_eeprom(sc, (uint8_t *)as, RL_EE_EADDR, 3);
		for (i = 0; i < ETHER_ADDR_LEN / 2; i++)
			as[i] = OSSwapLittleToHostInt16(as[i]);
		memcpy(eaddr, as, ETHER_ADDR_LEN);
	}

	/*
	 * Set RX length mask, TX poll request register
	 * and descriptor count.
	 */
	if (sc->sc_hwrev == RL_HWREV_8139CPLUS) {
		sc->rl_rxlenmask = RL_RDESC_STAT_FRAGLEN;
		sc->rl_txstart = RL_TXSTART;
	} else {
		sc->rl_rxlenmask = RL_RDESC_STAT_GFRAGLEN;
		sc->rl_txstart = RL_GTXSTART;
	}
	sc->rl_tx_desc_cnt = RE_TX_DESC_CNT;
	sc->rl_rx_desc_cnt = RE_RX_DESC_CNT;
	sc->rl_tx_ndescs = 2;	/* one buffer, and the pad descriptor */

	memcpy(sc->sc_enaddr, eaddr, ETHER_ADDR_LEN);

	for (rr = re_revisions; rr->re_name != NULL; rr++) {
		if (rr->re_chipid == sc->sc_hwrev)
			re_name = rr->re_name;
	}
	sc->rl_chipname = re_name;

	if (re_name == NULL)
		RE_LOG(sc, "unknown ASIC (0x%04x)", sc->sc_hwrev >> 16);
	else
		RE_LOG(sc, "%s (0x%04x), %s, address %02x:%02x:%02x:%02x:%02x:%02x",
		    re_name, sc->sc_hwrev >> 16,
		    (sc->rl_flags & RL_FLAG_MSI) ? "msi" : "legacy interrupt",
		    eaddr[0], eaddr[1], eaddr[2], eaddr[3], eaddr[4], eaddr[5]);

	re_wol(sc, 0);

	/* Take PHY out of power down mode. */
	if (sc->rl_flags & RL_FLAG_PHYWAKE_PM) {
		CSR_WRITE_1(sc, RL_PMCH, CSR_READ_1(sc, RL_PMCH) | 0x80);
		if (sc->sc_hwrev == RL_HWREV_8401E)
			CSR_WRITE_1(sc, 0xD1, CSR_READ_1(sc, 0xD1) & ~0x08);
	}
	if (sc->rl_flags & RL_FLAG_PHYWAKE) {
		re_gmii_writereg(sc, 1, 0x1f, 0);
		re_gmii_writereg(sc, 1, 0x0e, 0);
	}

	/* Do MII setup */
	sc->mii_flags = MIIF_DOPAUSE;
	sc->mii_media_sel = RE_MEDIA_AUTO;
	rgephy_attach(sc);

	return (0);
}

/*
 * Give the chip the buffer of RX slot idx (OpenBSD: re_newbuf, which loads a
 * fresh mbuf; here the slot's buffer was copied out already).
 */
static void
re_newbuf(struct rl_softc *sc, int idx)
{
	struct rl_desc	*d;
	u_int32_t	cmdstat;

	d = &sc->rl_rx_list[idx];
	d->rl_vlanctl = 0;
	cmdstat = RE_BUF_SIZE;
	if (idx == sc->rl_rx_desc_cnt - 1)
		cmdstat |= RL_RDESC_CMD_EOR;
	re_set_bufaddr(d, sc->rl_rx_buf_pa + (uint64_t)idx * RE_BUF_SIZE);
	d->rl_cmdstat = htole32(cmdstat);
	__sync_synchronize();
	cmdstat |= RL_RDESC_CMD_OWN;
	d->rl_cmdstat = htole32(cmdstat);
}

static void
re_tx_list_init(struct rl_softc *sc)
{
	memset(sc->rl_tx_list, 0, sc->rl_tx_desc_cnt * sizeof(struct rl_desc));
	memset(sc->rl_txq_used, 0, sizeof(sc->rl_txq_used));
	sc->rl_txq_prodidx = 0;
	sc->rl_txq_considx = 0;
	sc->sc_timer = 0;
}

static void
re_rx_list_init(struct rl_softc *sc)
{
	int i;

	memset(sc->rl_rx_list, 0, sc->rl_rx_desc_cnt * sizeof(struct rl_desc));
	sc->rl_rx_considx = 0;
	sc->rl_rxasm_on = 0;
	sc->rl_rxasm_len = 0;

	for (i = 0; i < sc->rl_rx_desc_cnt; i++)
		re_newbuf(sc, i);
}

/* append a whole RX buffer to the frame being put together */
static void
re_rxasm_add(struct rl_softc *sc, const uint8_t *buf, int len)
{
	if (sc->rl_rxasm_len + len > RL_RDESC_STAT_GFRAGLEN + 1) {
		sc->rl_rxasm_on = 0;	/* longer than any frame: drop it */
		return;
	}
	memcpy(sc->rl_rxasm + sc->rl_rxasm_len, buf, len);
	sc->rl_rxasm_len += len;
}

/*
 * RX handler for C+ and 8169. For the gigE chips, we support
 * the reception of jumbo frames that have been fragmented
 * across multiple 2K mbuf cluster buffers.
 */
int
re_rxeof(struct rl_softc *sc)
{
	int		i, n, total_len, rx = 0, len, csum;
	struct rl_desc	*cur_rx;
	u_int32_t	rxstat, rxvlan;
	const uint8_t	*buf, *data;

	for (i = sc->rl_rx_considx, n = 0; n < sc->rl_rx_desc_cnt;
	     i = RL_NEXT_RX_DESC(sc, i), n++) {
		cur_rx = &sc->rl_rx_list[i];
		rxstat = letoh32(cur_rx->rl_cmdstat);
		if ((rxstat & RL_RDESC_STAT_OWN) != 0)
			break;
		__sync_synchronize();
		rxstat = letoh32(cur_rx->rl_cmdstat);
		rxvlan = letoh32(cur_rx->rl_vlanctl);
		total_len = rxstat & sc->rl_rxlenmask;
		buf = sc->rl_rx_buf + (size_t)i * RE_BUF_SIZE;
		rx = 1;

		if ((sc->rl_flags & RL_FLAG_JUMBOV2) != 0 &&
		    (rxstat & (RL_RDESC_STAT_SOF | RL_RDESC_STAT_EOF)) !=
		    (RL_RDESC_STAT_SOF | RL_RDESC_STAT_EOF)) {
			sc->sc_ierror(sc->sc_ctx);
			re_newbuf(sc, i);
			continue;
		} else if (!(rxstat & RL_RDESC_STAT_EOF)) {
			if (!sc->rl_rxasm_on) {
				sc->rl_rxasm_on = 1;
				sc->rl_rxasm_len = 0;
			}
			re_rxasm_add(sc, buf, RE_BUF_SIZE);
			re_newbuf(sc, i);
			continue;
		}

		/*
		 * NOTE: for the 8139C+, the frame length field
		 * is always 12 bits in size, but for the gigE chips,
		 * it is 13 bits (since the max RX frame length is 16K).
		 * Unfortunately, all 32 bits in the status word
		 * were already used, so to make room for the extra
		 * length bit, Realtek took out the 'frame alignment
		 * error' bit and shifted the other status bits
		 * over one slot. The OWN, EOR, FS and LS bits are
		 * still in the same places. We have already extracted
		 * the frame length and checked the OWN bit, so rather
		 * than using an alternate bit mapping, we shift the
		 * status bits one space to the right so we can evaluate
		 * them using the 8169 status as though it was in the
		 * same format as that of the 8139C+.
		 */
		if (sc->sc_hwrev != RL_HWREV_8139CPLUS)
			rxstat >>= 1;

		/*
		 * if total_len > 2^13-1, both _RXERRSUM and _GIANT will be
		 * set, but if CRC is clear, it will still be a valid frame.
		 */
		if ((rxstat & RL_RDESC_STAT_RXERRSUM) != 0 &&
		    !(rxstat & RL_RDESC_STAT_RXERRSUM && !(total_len > 8191 &&
		    (rxstat & RL_RDESC_STAT_ERRS) == RL_RDESC_STAT_GIANT))) {
			sc->sc_ierror(sc->sc_ctx);
			/*
			 * If this is part of a multi-fragment packet,
			 * discard all the pieces.
			 */
			sc->rl_rxasm_on = 0;
			re_newbuf(sc, i);
			continue;
		}

		if (sc->rl_rxasm_on) {
			len = total_len % RE_BUF_SIZE;
			if (len == 0)
				len = RE_BUF_SIZE;
			/*
			 * Special case: if there's 4 bytes or less
			 * in this buffer, the mbuf can be discarded:
			 * the last 4 bytes is the CRC, which we don't
			 * care about anyway.
			 */
			if (len <= ETHER_CRC_LEN)
				sc->rl_rxasm_len -= (ETHER_CRC_LEN - len);
			else
				re_rxasm_add(sc, buf, len - ETHER_CRC_LEN);
			sc->rl_rxasm_on = 0;
			data = sc->rl_rxasm;
			len = sc->rl_rxasm_len;
			if (len != total_len - ETHER_CRC_LEN) {
				sc->sc_ierror(sc->sc_ctx);
				re_newbuf(sc, i);
				continue;
			}
		} else {
			data = buf;
			len = total_len - ETHER_CRC_LEN;
			if (len <= 0 || len > RE_BUF_SIZE) {
				sc->sc_ierror(sc->sc_ctx);
				re_newbuf(sc, i);
				continue;
			}
		}

		/* Do RX checksumming */
		csum = 0;
		if (sc->rl_flags & RL_FLAG_DESCV2) {
			/* Check IP header checksum */
			if (rxvlan & RL_RDESC_IPV4) {
				csum |= RE_RXCSUM_IP4;
				if (!(rxstat & RL_RDESC_STAT_IPSUMBAD))
					csum |= RE_RXCSUM_IP4_OK;
			}

			/* Check TCP/UDP checksum */
			if (rxvlan & (RL_RDESC_IPV4|RL_RDESC_IPV6)) {
				if (rxstat & RL_RDESC_STAT_TCP) {
					csum |= RE_RXCSUM_TCP;
					if (!(rxstat & RL_RDESC_STAT_TCPSUMBAD))
						csum |= RE_RXCSUM_TCP_OK;
				} else if (rxstat & RL_RDESC_STAT_UDP) {
					csum |= RE_RXCSUM_UDP;
					if (!(rxstat & RL_RDESC_STAT_UDPSUMBAD))
						csum |= RE_RXCSUM_UDP_OK;
				}
			}
		} else {
			/* Check IP header checksum */
			if (rxstat & RL_RDESC_STAT_PROTOID) {
				csum |= RE_RXCSUM_IP4;
				if (!(rxstat & RL_RDESC_STAT_IPSUMBAD))
					csum |= RE_RXCSUM_IP4_OK;
			}

			/* Check TCP/UDP checksum */
			if (RL_TCPPKT(rxstat)) {
				csum |= RE_RXCSUM_TCP;
				if (!(rxstat & RL_RDESC_STAT_TCPSUMBAD))
					csum |= RE_RXCSUM_TCP_OK;
			} else if (RL_UDPPKT(rxstat)) {
				csum |= RE_RXCSUM_UDP;
				if (!(rxstat & RL_RDESC_STAT_UDPSUMBAD))
					csum |= RE_RXCSUM_UDP_OK;
			}
		}

		sc->sc_input(sc->sc_ctx, data, len, csum);
		re_newbuf(sc, i);
	}

	sc->rl_rx_considx = i;

	return (rx);
}

int
re_txeof(struct rl_softc *sc)
{
	uint32_t	txstat;
	unsigned int	prod, cons;
	unsigned int	idx;
	int		free = 0, progress = 0;

	prod = sc->rl_txq_prodidx;
	cons = sc->rl_txq_considx;

	while (prod != cons) {
		idx = sc->rl_txq_descidx[cons];
		txstat = letoh32(sc->rl_tx_list[idx].rl_cmdstat);
		if (txstat & RL_TDESC_CMD_OWN) {
			free = 2;
			break;
		}

		sc->rl_txq_used[cons] = 0;

		if (txstat & (RL_TDESC_STAT_EXCESSCOL | RL_TDESC_STAT_COLCNT))
			sc->sc_oerror(sc->sc_ctx, 1);
		if (txstat & RL_TDESC_STAT_TXERRSUM)
			sc->sc_oerror(sc->sc_ctx, 0);

		cons = RL_NEXT_TX_DESC(sc, idx);
		free = progress = 1;
	}

	if (free == 0)
		return (0);

	sc->rl_txq_considx = cons;

	/*
	 * Some chips will ignore a second TX request issued while an
	 * existing transmission is in progress. If the transmitter goes
	 * idle but there are still packets waiting to be sent, we need
	 * to restart the channel here to flush them out. This only
	 * seems to be required with the PCIe devices.
	 */
	if (free == 2)
		re_txstart(sc);

	/*
	 * The watchdog counts from the last frame that left, not from the last
	 * one queued: OpenBSD sets if_timer for every frame and stops it here,
	 * so a dead chip was never noticed as long as something was queued
	 * every few seconds.
	 */
	if (cons == prod)
		sc->sc_timer = 0;
	else if (progress)
		sc->sc_timer = RE_TX_TIMEOUT;
	/*
	 * OpenBSD: ifq_restart when the queue was marked active-full.  Only when
	 * a slot came free: outputPacket looks here too when the ring is full,
	 * and a wake-up without room makes the queue try again at once, on the
	 * work loop, which then never lets go of its gate.  With a chip that
	 * stood still the watchdog's timer never ran again.
	 */
	if (progress)
		sc->sc_txdone(sc->sc_ctx);

	return (1);
}

void
re_tick(struct rl_softc *sc)
{
	re_begin(sc, 500);
	if (sc->sc_waitfails == sc->sc_waitseen)
		sc->sc_waitfails = 0;
	sc->sc_waitseen = sc->sc_waitfails;
	rgephy_service(sc, MII_TICK);

	if (sc->sc_idleintrs > RE_IDLE_INTRS && sc->sc_running)
		CSR_WRITE_2(sc, RL_IMR, sc->rl_intrs);
	sc->sc_idleintrs = 0;
	if ((sc->rl_flags & RL_FLAG_LINK) == 0)
		re_miibus_statchg(sc);
}

int
re_intr(struct rl_softc *sc)
{
	u_int16_t	status;
	int		claimed = 0, rx, tx;

	if (!sc->sc_running)
		return (0);

	/* Disable interrupts. */
	CSR_WRITE_2(sc, RL_IMR, 0);

	rx = tx = 0;
	status = CSR_READ_2(sc, RL_ISR);
	/* If the card has gone away the read returns 0xffff. */
	if (status == 0xffff)
		return (0);
	if (status)
		CSR_WRITE_2(sc, RL_ISR, status);

	if (status & RL_ISR_TIMEOUT_EXPIRED)
		claimed = 1;

	if (status & RL_INTRS_CPLUS) {
		if (status &
		    (sc->rl_rx_ack | RL_ISR_RX_ERR | RL_ISR_FIFO_OFLOW)) {
			rx |= re_rxeof(sc);
			claimed = 1;
		}

		if (status & (sc->rl_tx_ack | RL_ISR_TX_ERR)) {
			tx |= re_txeof(sc);
			claimed = 1;
		}

		if (status & RL_ISR_SYSTEM_ERR) {
			sc->sc_resets++;
			if (!sc->sc_card.pause)
				RE_LOG(sc, "system error, isr %04x cmd %02x txcfg %08x: chip reset",
			    status, CSR_READ_1(sc, RL_COMMAND), CSR_READ_4(sc, RL_TXCFG));
			re_fault(sc);
			/* an output queue that waited for the old ring goes on */
			sc->sc_txdone(sc->sc_ctx);
			claimed = 1;
		}
	}

	if (sc->rl_imtype == RL_IMTYPE_SIM) {
		if (sc->rl_timerintr) {
			if ((tx | rx) == 0) {
				/*
				 * Nothing needs to be processed, fallback
				 * to use TX/RX interrupts.
				 */
				re_setup_intr(sc, 1, RL_IMTYPE_NONE);

				/*
				 * Recollect, mainly to avoid the possible
				 * race introduced by changing interrupt
				 * masks.
				 */
				re_rxeof(sc);
				re_txeof(sc);
			} else
				CSR_WRITE_4(sc, RL_TIMERCNT, 1); /* reload */
		} else if (tx | rx) {
			/*
			 * Assume that using simulated interrupt moderation
			 * (hardware timer based) could reduce the interrupt
			 * rate.
			 */
			re_setup_intr(sc, 1, RL_IMTYPE_SIM);
		}
	}

	if (!sc->sc_running)
		return (claimed);
	if (tx | rx)
		sc->sc_idleintrs = 0;
	else if (++sc->sc_idleintrs > RE_IDLE_INTRS)
		return (claimed);	/* a status bit that never clears: re_tick turns them on again */
	CSR_WRITE_2(sc, RL_IMR, sc->rl_intrs);

	return (claimed);
}

/*
 * Is there work that no interrupt told us about?  Either the chip has a cause
 * up that it should have sent a message for, or it is done with descriptors we
 * have not looked at (the moderation timer never expired).  One lost message is
 * enough to stop receiving for good: the cause stays pending, and the chip only
 * sends the next one after IMR was written.
 */
int
re_unserved(struct rl_softc *sc)
{
	uint16_t status = CSR_READ_2(sc, RL_ISR);

	if (!sc->sc_running || status == 0xffff)
		return (0);
	if (status & sc->rl_intrs)
		return (1);
	if (!(letoh32(sc->rl_rx_list[sc->rl_rx_considx].rl_cmdstat) &
	    RL_RDESC_STAT_OWN))
		return (1);
	return (sc->rl_txq_considx != sc->rl_txq_prodidx &&
	    !(letoh32(sc->rl_tx_list[sc->rl_txq_descidx[
	    sc->rl_txq_considx]].rl_cmdstat) & RL_TDESC_CMD_OWN));
}

/*
 * re(4) computes the checksums of frames longer than RL_MTU in software on
 * JUMBOV2 chips (their checksum engine is off in jumbo mode); the IOKit side
 * asks here and finalizes the mbuf itself when the answer is yes.
 */
int
re_tx_csum_in_sw(struct rl_softc *sc, int len, int csum)
{
	return ((sc->rl_flags & RL_FLAG_JUMBOV2) && len > RL_MTU && csum != 0);
}

/*
 * Put the frame the IOKit side copied into TX slot idx (len bytes) on the
 * ring. Returns the number of descriptors used, 0 if none.
 */
int
re_encap(struct rl_softc *sc, unsigned int idx, int len, int csum)
{
	int		nsegs, curidx, lastidx, pad;
	struct rl_desc	*d;
	u_int32_t	cmdstat, vlanctl = 0, csum_flags = 0;

	/*
	 * Set up checksum offload. Note: checksum offload bits must
	 * appear in all descriptors of a multi-descriptor transmit
	 * attempt. This is according to testing done with an 8169
	 * chip. This is a requirement.
	 */

	/*
	 * Set RL_TDESC_CMD_IPCSUM if any checksum offloading
	 * is requested.  Otherwise, RL_TDESC_CMD_TCPCSUM/
	 * RL_TDESC_CMD_UDPCSUM does not take affect.
	 */
	if (csum & (RE_TXCSUM_IP4 | RE_TXCSUM_TCP | RE_TXCSUM_UDP)) {
		if (sc->rl_flags & RL_FLAG_DESCV2) {
			vlanctl |= RL_TDESC_CMD_IPCSUMV2;
			if (csum & RE_TXCSUM_TCP)
				vlanctl |= RL_TDESC_CMD_TCPCSUMV2;
			if (csum & RE_TXCSUM_UDP)
				vlanctl |= RL_TDESC_CMD_UDPCSUMV2;
		} else {
			csum_flags |= RL_TDESC_CMD_IPCSUM;
			if (csum & RE_TXCSUM_TCP)
				csum_flags |= RL_TDESC_CMD_TCPCSUM;
			if (csum & RE_TXCSUM_UDP)
				csum_flags |= RL_TDESC_CMD_UDPCSUM;
		}
	}

	nsegs = 1;
	pad = 0;

	/*
	 * With some of the Realtek chips, using the checksum offload
	 * support in conjunction with the autopadding feature results
	 * in the transmission of corrupt frames. For example, if we
	 * need to send a really small IP fragment that's less than 60
	 * bytes in size, and IP header checksumming is enabled, the
	 * resulting ethernet frame that appears on the wire will
	 * have garbled payload. To work around this, if TX IP checksum
	 * offload is enabled, we always manually pad short frames out
	 * to the minimum ethernet frame size.
	 */
	if ((sc->rl_flags & RL_FLAG_AUTOPAD) == 0 &&
	    len < RL_IP4CSUMTX_PADLEN &&
	    (csum & RE_TXCSUM_IP4) != 0) {
		pad = 1;
		nsegs++;
	}

	/*
	 * Map the frame into descriptors. We set the start-of-frame
	 * and end-of-frame markers, keep track of the end of the ring
	 * and set the ownership bit in all but the first descriptor.
	 * (The first one is handed over last.)
	 */
	curidx = idx;
	cmdstat = RL_TDESC_CMD_SOF;

	d = &sc->rl_tx_list[curidx];
	d->rl_vlanctl = htole32(vlanctl);
	re_set_bufaddr(d, sc->rl_tx_buf_pa + (uint64_t)curidx * RE_BUF_SIZE);
	cmdstat |= csum_flags | len;
	if (curidx == sc->rl_tx_desc_cnt - 1)
		cmdstat |= RL_TDESC_CMD_EOR;
	d->rl_cmdstat = htole32(cmdstat);
	lastidx = curidx;
	curidx = RL_NEXT_TX_DESC(sc, curidx);

	if (pad) {
		d = &sc->rl_tx_list[curidx];

		d->rl_vlanctl = htole32(vlanctl);
		re_set_bufaddr(d, sc->rl_txpad_pa);
		cmdstat = csum_flags |
		    RL_TDESC_CMD_OWN | RL_TDESC_CMD_EOF |
		    (RL_IP4CSUMTX_PADLEN + 1 - len);

		if (curidx == sc->rl_tx_desc_cnt - 1)
			cmdstat |= RL_TDESC_CMD_EOR;

		d->rl_cmdstat = htole32(cmdstat);

		lastidx = curidx;
	}

	/* d is already pointing at the last descriptor */
	d->rl_cmdstat |= htole32(RL_TDESC_CMD_EOF);

	/* Transfer ownership of packet to the chip. */
	d = &sc->rl_tx_list[idx];
	__sync_synchronize();
	d->rl_cmdstat |= htole32(RL_TDESC_CMD_OWN);
	__sync_synchronize();

	/* update info of TX queue and descriptors */
	sc->rl_txq_descidx[idx] = lastidx;
	sc->rl_txq_used[idx] = 1;
	if (sc->sc_timer == 0)
		sc->sc_timer = RE_TX_TIMEOUT;

	return (nsegs);
}

void
re_txstart(struct rl_softc *sc)
{
	CSR_WRITE_1(sc, sc->rl_txstart, RL_TXSTART_START);
}

/* free descriptors, counted as re_start does */
int
re_tx_free(struct rl_softc *sc)
{
	int	free, idx;

	free = sc->rl_txq_considx;
	idx = sc->rl_txq_prodidx;
	if (free <= idx)
		free += sc->rl_tx_desc_cnt;
	free -= idx;
	return (free);
}

/*
 * The PHY off for sleep without wake-on-LAN, and on again, as Realtek's BSD
 * driver does it (re_phy_power_down, re_phy_power_up).  Nothing is stored in
 * the chip for good.  RL_PMCH is written only from a value that came twice.
 */
static int
re_pmch(struct rl_softc *sc, uint8_t *val)
{
	*val = CSR_READ_1(sc, RL_PMCH);
	return (!re_gone(sc) && CSR_READ_1(sc, RL_PMCH) == *val);
}

void
re_phy_off(struct rl_softc *sc)
{
	uint8_t val;

	/* their management firmware may be using the link */
	if (sc->sc_hwrev == RL_HWREV_8168DP || sc->sc_hwrev == RL_HWREV_8168EP ||
	    sc->sc_hwrev == RL_HWREV_8168FP)
		return;
	if (!re_begin(sc, 100))
		return;
	sc->sc_phyoff = 1;
	re_gmii_writereg(sc, 1, 0x1f, 0);
	re_gmii_writereg(sc, 1, MII_BMCR, BMCR_AUTOEN | BMCR_PDOWN);
	if ((sc->rl_flags & RL_FLAG_PHYWAKE_PM) && re_pmch(sc, &val))
		CSR_WRITE_1(sc, RL_PMCH, val & ~0x80);
}

static void
re_phy_on(struct rl_softc *sc)
{
	uint8_t val;

	if ((sc->rl_flags & RL_FLAG_PHYWAKE_PM) && re_pmch(sc, &val))
		CSR_WRITE_1(sc, RL_PMCH, val | 0x80);
	re_gmii_writereg(sc, 1, 0x1f, 0);
	if (sc->rl_flags & RL_FLAG_PHYWAKE)
		re_gmii_writereg(sc, 1, 0x0e, 0);
	re_gmii_writereg(sc, 1, MII_BMCR, BMCR_AUTOEN);
	sc->sc_phyoff = 0;
}

int
re_init(struct rl_softc *sc)
{
	u_int16_t	cfg;
	uint32_t	rxcfg;
	union {
		u_int32_t align_dummy;
		u_char eaddr[ETHER_ADDR_LEN + 2];
	} eaddr;

	/*
	 * Cancel pending I/O and free all RX/TX buffers.
	 */
	sc->sc_waitfails = 0;
	re_stop(sc);
	if (!re_begin(sc, 1500))
		return (-1);

	if (sc->sc_phyoff)
		re_phy_on(sc);

	/* Put controller into known state. */
	re_reset(sc);

	/*
	 * Enable C+ RX and TX mode, as well as RX checksum offload.
	 * We must configure the C+ register before all others.
	 * (OpenBSD also turns on VLAN stripping; the macOS side does not
	 * take tags from the descriptor, so tags stay in the frame.)
	 */
	cfg = RL_CPLUSCMD_TXENB | RL_CPLUSCMD_PCI_MRW |
	    RL_CPLUSCMD_RXCSUM_ENB;

	if (sc->rl_flags & RL_FLAG_MACSTAT)
		cfg |= RL_CPLUSCMD_MACSTAT_DIS;
	else
		cfg |= RL_CPLUSCMD_RXENB;

	CSR_WRITE_2(sc, RL_CPLUS_CMD, cfg);

	/*
	 * Init our MAC address.  Even though the chipset
	 * documentation doesn't mention it, we need to enter "Config
	 * register write enable" mode to modify the ID registers.
	 */
	memset(&eaddr, 0, sizeof(eaddr));
	memcpy(eaddr.eaddr, sc->sc_enaddr, ETHER_ADDR_LEN);
	CSR_WRITE_1(sc, RL_EECMD, RL_EEMODE_WRITECFG);
	CSR_WRITE_4(sc, RL_IDR4,
	    htole32(*(u_int32_t *)(&eaddr.eaddr[4])));
	CSR_WRITE_4(sc, RL_IDR0,
	    htole32(*(u_int32_t *)(&eaddr.eaddr[0])));
	/*
	 * Protect config register again
	 */
	CSR_WRITE_1(sc, RL_EECMD, RL_EEMODE_OFF);

	if (sc->sc_fifo != NULL)
		re_fifo_setup(sc);
	else if ((sc->rl_flags & RL_FLAG_JUMBOV2) != 0)
		re_set_jumbo(sc);

	/*
	 * For C+ mode, initialize the RX descriptors and mbufs.
	 */
	re_rx_list_init(sc);
	re_tx_list_init(sc);

	re_load_rings(sc);
	/* a card that takes no writes still has other addresses: it must not transfer */
	if (CSR_READ_4(sc, RL_RXLIST_ADDR_LO) != RL_ADDR_LO(sc->rl_rx_list_pa) ||
	    CSR_READ_4(sc, RL_RXLIST_ADDR_HI) != RL_ADDR_HI(sc->rl_rx_list_pa) ||
	    CSR_READ_4(sc, RL_TXLIST_ADDR_LO) != RL_ADDR_LO(sc->rl_tx_list_pa) ||
	    CSR_READ_4(sc, RL_TXLIST_ADDR_HI) != RL_ADDR_HI(sc->rl_tx_list_pa) ||
	    !anaInTime(&sc->sc_card))
		return (-1);

	/*
	 * Not before: until here the chip may still hold the ring addresses of whoever had it last (the firmware's network
	 * boot, another system before a warm restart), and it reads there as soon as it may (seen on an RTL8111G, DMAR faults).
	 */
	sc->sc_busmaster(sc->sc_ctx, 1);

	if (sc->rl_flags & RL_FLAG_RXDV_GATED)
		CSR_WRITE_4(sc, RL_MISC, CSR_READ_4(sc, RL_MISC) &
		    ~0x00080000);

	/*
	 * Set the initial TX and RX configuration.
	 */
	if (sc->sc_fifo != NULL) {
		CSR_WRITE_4(sc, RL_TXCFG, RL_TXCFG_CONFIG | RL_TXCFG_AUTOFIFO);
		rxcfg = sc->sc_fifo->rxcfg;
	} else {
		CSR_WRITE_4(sc, RL_TXCFG, RL_TXCFG_CONFIG);
		CSR_WRITE_1(sc, RL_EARLY_TX_THRESH, 16);
		rxcfg = RL_RXCFG_CONFIG;
		if (sc->rl_flags & RL_FLAG_EARLYOFF)
			rxcfg |= RL_RXCFG_EARLYOFF;
		else if (sc->rl_flags & RL_FLAG_EARLYOFFV2)
			rxcfg |= RL_RXCFG_EARLYOFFV2;
	}
	CSR_WRITE_4(sc, RL_RXCFG, rxcfg);

	/*
	 * Enable transmit and receive.
	 */
	CSR_WRITE_1(sc, RL_COMMAND, RL_CMD_TX_ENB | RL_CMD_RX_ENB);

	/* Program promiscuous mode and multicast filters. */
	re_iff(sc);

	/*
	 * Running from here on, before interrupts are enabled (OpenBSD sets it
	 * last and holds its handler off with splnet; our filter runs at once).
	 * re_setup_intr starts the moderation timer, 120 us here.  When it ran
	 * out before sc_running was set, the filter turned the message away
	 * with its cause still pending, and the chip sends no other until IMR
	 * is written again: a card with link and no traffic.
	 */
	sc->sc_running = 1;
	__sync_synchronize();

	/*
	 * Enable interrupts.  Old causes are cleared first: OpenBSD does it
	 * after re_setup_intr, and wipes out the timer's only cause when that
	 * took longer than the timer; the next one comes when the counter has
	 * wrapped, 34 s later.
	 */
	CSR_WRITE_2(sc, RL_ISR, sc->rl_intrs);
	re_setup_intr(sc, 1, sc->rl_imtype);

	/* Start RX/TX process. */
	CSR_WRITE_4(sc, RL_MISSEDPKT, 0);

	/*
	 * For 8169 gigE NICs, set the max allowed RX packet
	 * size so we can receive jumbo frames.
	 */
	if (sc->sc_hwrev != RL_HWREV_8139CPLUS) {
		if (sc->rl_flags & RL_FLAG_PCIE &&
		    (sc->rl_flags & RL_FLAG_JUMBOV2) == 0)
			CSR_WRITE_2(sc, RL_MAXRXPKTLEN, RE_BUF_SIZE);
		else
			CSR_WRITE_2(sc, RL_MAXRXPKTLEN, 16383);
	}

	CSR_WRITE_1(sc, sc->rl_cfg1, CSR_READ_1(sc, sc->rl_cfg1) |
	    RL_CFG1_DRVLOAD);

	sc->rl_flags &= ~RL_FLAG_LINK;
	rgephy_service(sc, MII_MEDIACHG);
	if (sc->sc_waitfails >= RE_DEAD_WAITS || !anaInTime(&sc->sc_card)) {
		re_stop(sc);
		return (-1);
	}

	return (0);
}

/* The running chip reports a bus error or stands still: set it up again, at once the first time. If that did not help for
 * a minute it stays off, and re_recover tries again after growing pauses. */
void
re_fault(struct rl_softc *sc)
{
	if (anaTrouble(&sc->sc_card))
		re_init(sc);
	else
		re_stop(sc);
}

/* Once a second while the interface is on: notice a card that no longer answers, and set a stopped one up again. Returns 2
 * when it runs again, 1 when it has for a minute after the log said it does not, -1 when the log should say that (once). */
int
re_recover(struct rl_softc *sc)
{
	int first;

	if (sc->sc_running) {
		/* no PHY access ends any more: the registers stand still */
		if (!re_gone(sc) && sc->sc_waitfails < RE_DEAD_WAITS) {
			anaFine(&sc->sc_card);
			if (sc->sc_goneSaid && !sc->sc_card.pause) {
				sc->sc_goneSaid = 0;
				return (1);
			}
			return (0);
		}
		re_stop(sc);
	} else if (!anaAgain(&sc->sc_card))
		return (0);
	else if (re_init(sc) == 0)
		return (2);
	anaFailed(&sc->sc_card);
	first = !sc->sc_goneSaid;
	sc->sc_goneSaid = 1;
	return (first ? -1 : 0);
}

/*
 * Stop the adapter (OpenBSD also frees the RX/TX mbufs here; our buffers
 * stay with their slots).
 */
void
re_stop(struct rl_softc *sc)
{
	int	i;

	re_begin(sc, 500);
	sc->sc_timer = 0;
	sc->rl_flags &= ~RL_FLAG_LINK;
	sc->rl_timerintr = 0;

	sc->sc_running = 0;

	/*
	 * Disable accepting frames to put RX MAC into idle state.
	 * Otherwise it's possible to get frames while stop command
	 * execution is in progress and controller can DMA the frame
	 * to already freed RX buffer during that period.
	 */
	CSR_WRITE_4(sc, RL_RXCFG, CSR_READ_4(sc, RL_RXCFG) &
	    ~(RL_RXCFG_RX_ALLPHYS | RL_RXCFG_RX_BROAD | RL_RXCFG_RX_INDIV |
	    RL_RXCFG_RX_MULTI));

	if (sc->rl_flags & RL_FLAG_WAIT_TXPOLL) {
		for (i = RL_TIMEOUT; i > 0; i--) {
			if ((CSR_READ_1(sc, sc->rl_txstart) &
			    RL_TXSTART_START) == 0)
				break;
			DELAY(20);
		}
		if (i == 0 && !re_gone(sc) && !sc->sc_goneSaid)
			RE_LOG(sc, "stopping TX poll timed out!");
		CSR_WRITE_1(sc, RL_COMMAND, 0x00);
	} else if (sc->rl_flags & RL_FLAG_CMDSTOP) {
		CSR_WRITE_1(sc, RL_COMMAND, RL_CMD_STOPREQ | RL_CMD_TX_ENB |
		    RL_CMD_RX_ENB);
		if (sc->rl_flags & RL_FLAG_CMDSTOP_WAIT_TXQ) {
			for (i = RL_TIMEOUT; i > 0; i--) {
				if ((CSR_READ_4(sc, RL_TXCFG) &
				    RL_TXCFG_QUEUE_EMPTY) != 0)
					break;
				DELAY(100);
			}
			if (i == 0 && !sc->sc_goneSaid)
				RE_LOG(sc, "stopping TXQ timed out!");
		}
	} else
		CSR_WRITE_1(sc, RL_COMMAND, 0x00);
	DELAY(1000);
	CSR_WRITE_2(sc, RL_IMR, 0x0000);
	CSR_WRITE_2(sc, RL_ISR, 0xFFFF);

	/* "stop" is a request: reset, then take the right to transfer away, before anybody reuses the rings' memory */
	re_reset(sc);
	sc->sc_busmaster(sc->sc_ctx, 0);

	/* OpenBSD: mii_down; the PHY state is simply forgotten */
	sc->mii_active = 0;
	sc->rl_rxasm_on = 0;
}

static void
re_setup_hw_im(struct rl_softc *sc)
{
	/*
	 * Interrupt moderation
	 *
	 * 0xABCD
	 * A - unknown (maybe TX related)
	 * B - TX timer (unit: 25us)
	 * C - unknown (maybe RX related)
	 * D - RX timer (unit: 25us)
	 *
	 *
	 * re(4)'s interrupt moderation is actually controlled by
	 * two variables, like most other NICs (bge, bnx etc.)
	 * o  timer
	 * o  number of packets [P]
	 *
	 * The logic relationship between these two variables is
	 * similar to other NICs too:
	 * if (timer expire || packets > [P])
	 *     Interrupt is delivered
	 *
	 * Currently we only know how to set 'timer', but not
	 * 'number of packets', which should be ~30, as far as I
	 * tested (sink ~900Kpps, interrupt rate is 30KHz)
	 */
	CSR_WRITE_2(sc, RL_IM,
		    RL_IM_RXTIME(sc->rl_rx_time) |
		    RL_IM_TXTIME(sc->rl_tx_time) |
		    RL_IM_MAGIC);
}

static void
re_disable_hw_im(struct rl_softc *sc)
{
	if (sc->rl_flags & RL_FLAG_HWIM)
		CSR_WRITE_2(sc, RL_IM, 0);
}

static void
re_setup_sim_im(struct rl_softc *sc)
{
	if (sc->sc_hwrev == RL_HWREV_8139CPLUS)
		CSR_WRITE_4(sc, RL_TIMERINT, 0x400); /* XXX */
	else {
		u_int32_t nticks;

		/*
		 * Datasheet says tick decreases at bus speed,
		 * but it seems the clock runs a little bit
		 * faster, so we do some compensation here.
		 */
		nticks = (sc->rl_sim_time * sc->rl_bus_speed * 8) / 5;
		CSR_WRITE_4(sc, RL_TIMERINT_8169, nticks);
	}
	CSR_WRITE_4(sc, RL_TIMERCNT, 1); /* reload */
	sc->rl_timerintr = 1;
}

static void
re_disable_sim_im(struct rl_softc *sc)
{
	if (sc->sc_hwrev == RL_HWREV_8139CPLUS)
		CSR_WRITE_4(sc, RL_TIMERINT, 0);
	else
		CSR_WRITE_4(sc, RL_TIMERINT_8169, 0);
	sc->rl_timerintr = 0;
}

static void
re_config_imtype(struct rl_softc *sc, int imtype)
{
	switch (imtype) {
	case RL_IMTYPE_HW:
		/* FALLTHROUGH */
	case RL_IMTYPE_NONE:
		sc->rl_intrs = RL_INTRS_CPLUS;
		sc->rl_rx_ack = RL_ISR_RX_OK | RL_ISR_FIFO_OFLOW |
				RL_ISR_RX_OVERRUN;
		sc->rl_tx_ack = RL_ISR_TX_OK;
		break;

	case RL_IMTYPE_SIM:
		sc->rl_intrs = RL_INTRS_TIMER;
		sc->rl_rx_ack = RL_ISR_TIMEOUT_EXPIRED;
		sc->rl_tx_ack = RL_ISR_TIMEOUT_EXPIRED;
		break;

	default:
		RE_LOG(sc, "unknown imtype %d", imtype);
		break;
	}
}

/* The extended registers of the 8168G and later (Realtek's re_eri_read and re_eri_write, whole words only) */
static uint32_t
re_eri_read(struct rl_softc *sc, int reg)
{
	int i;

	CSR_WRITE_4(sc, RL_ERIAR, RL_ERIAR_BYTES | reg);
	for (i = 0; i < 10; i++) {
		DELAY(100);
		if (CSR_READ_4(sc, RL_ERIAR) & RL_ERIAR_FLAG)
			break;
	}
	return (CSR_READ_4(sc, RL_ERIDR));
}

static void
re_eri_set(struct rl_softc *sc, int reg, uint32_t clear, uint32_t set)
{
	uint32_t v = clear == 0xffffffff ? 0 : re_eri_read(sc, reg) & ~clear;
	int i;

	CSR_WRITE_4(sc, RL_ERIDR, v | set);
	CSR_WRITE_4(sc, RL_ERIAR, RL_ERIAR_FLAG | RL_ERIAR_BYTES | reg);
	for (i = 0; i < 10; i++) {
		DELAY(100);
		if (!(CSR_READ_4(sc, RL_ERIAR) & RL_ERIAR_FLAG))
			break;
	}
}

/*
 * What Realtek's own BSD driver sets for the FIFOs and OpenBSD leaves as the
 * chip comes out of its reset, per chip version (re_check_mac_version,
 * re_hw_common, re_hw_start_unlock of rtl_bsd_drv 1.102; MTU 1500).  Seen on
 * an RTL8111G (rev. 0x0c) without it, under load in both directions: within
 * seconds the receiver (FIFO overflow, frames counted as missed, free
 * descriptors not taken) or the transmitter stands still until the chip is
 * reset, again and again (14 times in 2 x 90 s; with it not once in 2 x 200 s).
 *
 * Its power saving, PHY and management controller settings are not here.
 */
#define RE_FIFO_REV	0x7cf00000

static const struct re_eri re_eri_8168g[] = {		/* its MACFG_56 to 60 */
	{ 0x0c8, 0xffffffff, 0x00080002 }, { 0x0cc, 0x0000ffff, 0x38 }, { 0x0d0, 0x0000ffff, 0x48 },
	{ 0x0e8, 0xffffffff, 0x00100006 }, { 0x5f0, 0x0000ffff, 0x4f87 }, { 0x2fc, 0x7, 0x1 }, { 0x1b0, 0x1000, 0 }, { 0 }
};
static const struct re_eri re_eri_8168h[] = {		/* its MACFG_68, 69, 74, 75 */
	{ 0x0c8, 0xffffffff, 0x00080002 }, { 0x0cc, 0x0000ffff, 0x38 }, { 0x0d0, 0x0000ffff, 0x48 },
	{ 0x0e8, 0xffffffff, 0x00100006 }, { 0x5f0, 0x00000f0f, 0 }, { 0x2fc, 0x7, 0x1 }, { 0x1b0, 0x1000, 0 }, { 0 }
};

static const struct re_fifo re_fifos[] = {
	{ 0x4c000000, 0x8f00, 4, 0x3f, re_eri_8168g },	/* 8168G */
	{ 0x4c100000, 0x8f00, 4, 0x3f, re_eri_8168g },
	{ 0x50800000, 0x8f00, 4, 0x3f, re_eri_8168g },	/* 8168GU, 8106EUS */
	{ 0x50900000, 0x8f00, 4, 0x3f, re_eri_8168g },
	{ 0x5c800000, 0x8f00, 4, 0x3f, re_eri_8168g },	/* 8411B */
	{ 0x54000000, 0x8f00, 4, 0x3f, re_eri_8168h },	/* 8168H, 8107E */
	{ 0x54100000, 0x8f00, 4, 0x3f, re_eri_8168h },
};

static const struct re_fifo *
re_fifo_find(uint32_t txcfg)
{
	for (const struct re_fifo &f : re_fifos)
		if (f.rev == (txcfg & RE_FIFO_REV))
			return (&f);
	return (NULL);
}

static void
re_fifo_setup(struct rl_softc *sc)
{
	const struct re_fifo *f = sc->sc_fifo;
	const struct re_eri *e;

	CSR_WRITE_1(sc, RL_EECMD, RL_EEMODE_WRITECFG);

	for (e = f->eri; e->reg != 0; e++)
		re_eri_set(sc, e->reg, e->clear, e->set);
	CSR_WRITE_1(sc, 0x1b, CSR_READ_1(sc, 0x1b) & ~0x07);
	CSR_WRITE_1(sc, RL_TDFNR, f->tdfnr);

	/*
	 * OpenBSD sets the 8168C's jumbo bits on these too, and they may still
	 * be there from an older driver; Realtek's knows no such bits here.
	 */
	CSR_WRITE_1(sc, RL_CFG3, CSR_READ_1(sc, RL_CFG3) & ~RL_CFG3_JUMBO_EN0);
	CSR_WRITE_1(sc, RL_CFG4, CSR_READ_1(sc, RL_CFG4) & ~RL_CFG4_JUMBO_EN1);
	CSR_WRITE_1(sc, RL_EARLY_TX_THRESH, f->mtps);

	CSR_WRITE_1(sc, RL_EECMD, RL_EEMODE_OFF);
}

static void
re_set_jumbo(struct rl_softc *sc)
{
	CSR_WRITE_1(sc, RL_EECMD, RL_EEMODE_WRITECFG);
	CSR_WRITE_1(sc, RL_CFG3, CSR_READ_1(sc, RL_CFG3) |
	    RL_CFG3_JUMBO_EN0);

	switch (sc->sc_hwrev) {
	case RL_HWREV_8168DP:
		break;
	case RL_HWREV_8168E:
		CSR_WRITE_1(sc, RL_CFG4, CSR_READ_1(sc, RL_CFG4) |
		    RL_CFG4_8168E_JUMBO_EN1);
		break;
	default:
		CSR_WRITE_1(sc, RL_CFG4, CSR_READ_1(sc, RL_CFG4) |
		    RL_CFG4_JUMBO_EN1);
		break;
	}

	CSR_WRITE_1(sc, RL_EECMD, RL_EEMODE_OFF);
}

void
re_setup_intr(struct rl_softc *sc, int enable_intrs, int imtype)
{
	re_config_imtype(sc, imtype);

	if (enable_intrs)
		CSR_WRITE_2(sc, RL_IMR, sc->rl_intrs);
	else
		CSR_WRITE_2(sc, RL_IMR, 0);

	switch (imtype) {
	case RL_IMTYPE_NONE:
		re_disable_sim_im(sc);
		re_disable_hw_im(sc);
		break;

	case RL_IMTYPE_HW:
		re_disable_sim_im(sc);
		re_setup_hw_im(sc);
		break;

	case RL_IMTYPE_SIM:
		re_disable_hw_im(sc);
		re_setup_sim_im(sc);
		break;

	default:
		RE_LOG(sc, "unknown imtype %d", imtype);
		break;
	}
}

int
re_wol(struct rl_softc *sc, int enable)
{
	u_int8_t val;

	if (enable) {
		if ((CSR_READ_1(sc, sc->rl_cfg1) & RL_CFG1_PME) == 0) {
			RE_LOG(sc, "power management is disabled, cannot do WOL");
			return (-1);
		}
		if ((CSR_READ_1(sc, sc->rl_cfg2) & RL_CFG2_AUXPWR) == 0)
			RE_LOG(sc, "no auxiliary power, cannot do WOL from D3 "
			    "(power-off) state");
	}

	re_iff(sc);

	/* Temporarily enable write to configuration registers. */
	CSR_WRITE_1(sc, RL_EECMD, RL_EEMODE_WRITECFG);

	/* Always disable all wake events except magic packet. */
	if (enable) {
		val = CSR_READ_1(sc, sc->rl_cfg5);
		val &= ~(RL_CFG5_WOL_UCAST | RL_CFG5_WOL_MCAST |
		    RL_CFG5_WOL_BCAST);
		CSR_WRITE_1(sc, sc->rl_cfg5, val);

		val = CSR_READ_1(sc, sc->rl_cfg3);
		val |= RL_CFG3_WOL_MAGIC;
		val &= ~RL_CFG3_WOL_LINK;
		CSR_WRITE_1(sc, sc->rl_cfg3, val);
	} else {
		val = CSR_READ_1(sc, sc->rl_cfg5);
		val &= ~(RL_CFG5_WOL_UCAST | RL_CFG5_WOL_MCAST |
		    RL_CFG5_WOL_BCAST);
		CSR_WRITE_1(sc, sc->rl_cfg5, val);

		val = CSR_READ_1(sc, sc->rl_cfg3);
		val &= ~(RL_CFG3_WOL_MAGIC | RL_CFG3_WOL_LINK);
		CSR_WRITE_1(sc, sc->rl_cfg3, val);
	}

	CSR_WRITE_1(sc, RL_EECMD, RL_EEMODE_OFF);

	return (0);
}

#define RE_DTCCR_CMD		(1U << 3)
#define RE_DTCCR_LO		0x10
#define RE_DTCCR_HI		0x14

/* OpenBSD: re_kstat_read. Dumps the tally counters into sc->rl_stats. */
int
re_stats_read(struct rl_softc *sc)
{
	uint64_t addr;
	uint32_t reg = 0;
	uint8_t command;
	int tmo;

	command = CSR_READ_1(sc, RL_COMMAND);
	if (!(command & RL_CMD_RX_ENB) || command == 0xff)
		return (-1);

	addr = sc->rl_stats_pa;

	CSR_WRITE_4(sc, RE_DTCCR_HI, RL_ADDR_HI(addr));
	(void)CSR_READ_1(sc, RL_COMMAND);
	CSR_WRITE_4(sc, RE_DTCCR_LO, RL_ADDR_LO(addr));
	CSR_WRITE_4(sc, RE_DTCCR_LO, RL_ADDR_LO(addr) | RE_DTCCR_CMD);

	tmo = 1000;
	do {
		reg = CSR_READ_4(sc, RE_DTCCR_LO);
		if (!(reg & RE_DTCCR_CMD))
			break;

		DELAY(10);
	} while (--tmo);

	if (reg & RE_DTCCR_CMD)
		return (-1);

	__sync_synchronize();
	return (0);
}
