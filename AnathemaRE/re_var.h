/*	$OpenBSD: rtl81x9reg.h,v 1.105 2024/05/13 01:15:50 jsg Exp $	*/

/*
 * Copyright (c) 1997, 1998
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
 * $FreeBSD: src/sys/pci/if_rlreg.h,v 1.14 1999/10/21 19:42:03 wpaul Exp $
 */
/*
 * Portions from OpenBSD's sys/dev/ic/revar.h:
 *	$OpenBSD: revar.h,v 1.8 2024/01/19 03:46:15 dlg Exp $
 *
 * Copyright (c) 2005 Peter Valchev <pvalchev@openbsd.org>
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
 * AnathemaRE's softc. The fields and flag values are OpenBSD's struct rl_softc
 * (rtl81x9reg.h above); what OpenBSD keeps in mbufs, bus_dma maps, ifnet,
 * ifmedia and mii_data is replaced by fixed DMA buffers and plain fields that
 * the IOKit side (AnathemaRE.cpp) fills in and reads.
 */
#ifndef ANATHEMA_RE_VAR_H
#define ANATHEMA_RE_VAR_H

#include <stdint.h>
#include <sys/types.h>
#include <sys/cdefs.h>
#ifndef __packed
#define __packed		__attribute__((__packed__))
#endif
#ifndef __aligned
#define __aligned(x)	__attribute__((__aligned__(x)))
#endif
#include "rtl81x9reg.h"
#include "re_mii.h"

#ifndef ETHER_ADDR_LEN
#define ETHER_ADDR_LEN		6
#endif
#ifndef ETHER_HDR_LEN
#define ETHER_HDR_LEN		14
#endif
#ifndef ETHER_CRC_LEN
#define ETHER_CRC_LEN		4
#endif
#ifndef ETHER_VLAN_ENCAP_LEN
#define ETHER_VLAN_ENCAP_LEN	4
#endif
#ifndef ETHERMTU
#define ETHERMTU		1500
#endif

/* Ring sizes and buffers. OpenBSD uses 1024-entry rings with one mbuf per
 * slot; here every slot owns a fixed 2 KB buffer that frames are copied
 * through, and 256 entries are plenty for a gigabit port. */
#define RE_TX_DESC_CNT		256
#define RE_RX_DESC_CNT		256
#define RE_BUF_SIZE		2048
#define RE_MAX_FRAME		(ETHERMTU + ETHER_HDR_LEN + ETHER_VLAN_ENCAP_LEN)
#define RE_MAX_MCAST		64

/* rl_flags: identical to OpenBSD's */
#define	RL_FLAG_MSI		0x00000001
#define	RL_FLAG_PCI64		0x00000002
#define	RL_FLAG_PCIE		0x00000004
#define	RL_FLAG_PHYWAKE		0x00000008
#define	RL_FLAG_PAR		0x00000010
#define	RL_FLAG_DESCV2		0x00000020
#define	RL_FLAG_MACSTAT		0x00000040
#define	RL_FLAG_HWIM		0x00000080
#define	RL_FLAG_TIMERINTR	0x00000100
#define	RL_FLAG_MACRESET	0x00000200
#define	RL_FLAG_CMDSTOP		0x00000400
#define	RL_FLAG_MACSLEEP	0x00000800
#define	RL_FLAG_AUTOPAD		0x00001000
#define	RL_FLAG_LINK		0x00002000
#define	RL_FLAG_PHYWAKE_PM	0x00004000
#define	RL_FLAG_EARLYOFF	0x00008000
#define	RL_FLAG_EARLYOFFV2	0x00010000
#define	RL_FLAG_RXDV_GATED	0x00020000
#define	RL_FLAG_FASTETHER	0x00040000
#define	RL_FLAG_CMDSTOP_WAIT_TXQ 0x00080000
#define	RL_FLAG_JUMBOV2		0x00100000
#define	RL_FLAG_WOL_MANLINK	0x00200000
#define	RL_FLAG_WAIT_TXPOLL	0x00400000
#define	RL_FLAG_WOLRXENB	0x00800000

#define	RL_IMTYPE_NONE		0
#define	RL_IMTYPE_SIM		1	/* simulated */
#define	RL_IMTYPE_HW		2	/* hardware based */

/* the PHY address re_gmii_readreg answers on */
#define RE_PHY_ADDR		7

/* media, standing in for ifmedia/mii_data */
enum re_media { RE_MEDIA_AUTO, RE_MEDIA_10, RE_MEDIA_100, RE_MEDIA_1000, RE_MEDIA_NONE };

/* receive checksum results handed to the IOKit side */
#define RE_RXCSUM_IP4		0x01	/* IPv4 header checked */
#define RE_RXCSUM_IP4_OK	0x02
#define RE_RXCSUM_TCP_OK	0x04
#define RE_RXCSUM_UDP_OK	0x08
#define RE_RXCSUM_TCP		0x10	/* TCP checksum checked */
#define RE_RXCSUM_UDP		0x20

/* transmit checksum requests from the IOKit side */
#define RE_TXCSUM_IP4		0x01
#define RE_TXCSUM_TCP		0x02
#define RE_TXCSUM_UDP		0x04

#include "../shared/net_card.h"

/* A PHY that never answers costs half a millisecond an access and is asked thousands of times: after this many
 * it is not asked again until the next setup (re_recover starts one). */
#define RE_DEAD_WAITS	4
/* interrupts in a row that brought nothing: more than this is a stuck status bit, off until the next tick. In a row: with
 * moderation by the chip's timer every second one is empty on a healthy link */
#define RE_IDLE_INTRS	200

struct rl_softc {
	const char		*sc_name;	/* "AnathemaRE" in log lines */
	volatile uint8_t	*rl_regs;	/* mapped register BAR */
	uint32_t		sc_hwrev;
	const struct re_fifo	*sc_fifo;	/* Realtek's FIFO settings for this version, NULL: none known */
	uint16_t		sc_product;
	int			rl_max_mtu;
	int			rl_bus_speed;
	int			rl_eewidth;
	uint32_t		rl_cfg0, rl_cfg1, rl_cfg2, rl_cfg3, rl_cfg4, rl_cfg5;
	uint32_t		rl_rxlenmask;
	int			rl_txstart;
	uint32_t		rl_flags;
	uint16_t		rl_intrs;
	uint16_t		rl_tx_ack;
	uint16_t		rl_rx_ack;
	int			rl_tx_time;
	int			rl_rx_time;
	int			rl_sim_time;
	int			rl_imtype;
	int			rl_timerintr;
	const char		*rl_chipname;

	/* interface state (OpenBSD: ifnet) */
	uint8_t			sc_enaddr[ETHER_ADDR_LEN];
	int			sc_up;		/* IFF_UP */
	int			sc_running;	/* IFF_RUNNING */
	int			sc_promisc;	/* IFF_PROMISC */
	int			sc_allmulti;	/* IFF_ALLMULTI */
	int			sc_waitfails;	/* PHY accesses that never ended, since a tick without one */
	int			sc_waitseen;	/* as many as at the last tick */
	int			sc_phyoff;	/* re_phy_off: re_init switches it on again */
	int			sc_goneSaid;	/* the log has the line about it */
	uint32_t		sc_idleintrs;	/* interrupts without work, in a row */
	struct AnaCard		sc_card;	/* how long a call may still wait, and when to set a stopped chip up again */
	int			sc_timer;	/* if_timer, the TX watchdog */
	uint32_t		sc_resets;	/* chip resets because something went wrong */
	uint32_t		sc_mcast_cnt;
	uint8_t			sc_mcast[RE_MAX_MCAST][ETHER_ADDR_LEN];

	/* rings (OpenBSD: rl_list_data) */
	struct rl_desc		*rl_tx_list;
	uint64_t		rl_tx_list_pa;
	struct rl_desc		*rl_rx_list;
	uint64_t		rl_rx_list_pa;
	uint64_t		rl_txpad_pa;	/* RL_IP4CSUMTX_PADLEN zero bytes */
	uint8_t			*rl_tx_buf;
	uint64_t		rl_tx_buf_pa;
	uint8_t			*rl_rx_buf;
	uint64_t		rl_rx_buf_pa;
	int			rl_tx_desc_cnt;
	int			rl_rx_desc_cnt;
	int			rl_tx_ndescs;
	int			rl_txq_prodidx;
	int			rl_txq_considx;
	int			rl_txq_descidx[RE_TX_DESC_CNT];	/* last descriptor of the frame in each slot */
	int			rl_txq_used[RE_TX_DESC_CNT];
	int			rl_rx_considx;
	/* a frame that spans RX buffers (8169-era chips without JUMBOV2) */
	uint8_t			*rl_rxasm;
	int			rl_rxasm_len;
	int			rl_rxasm_on;

	/* tally counters (OpenBSD: re_kstat_softc) */
	struct re_stats		*rl_stats;
	uint64_t		rl_stats_pa;

	/* the PHY (OpenBSD: mii_softc + mii_data) */
	uint32_t		mii_id1, mii_id2;
	int			mii_capabilities;
	int			mii_extcapabilities;
	int			mii_ticks;
	int			mii_anegticks;
	int			mii_flags;
	enum re_media		mii_media_sel;	/* the selected medium */
	int			mii_media_sel_fdx;
	int			mii_master;
	int			mii_active;	/* IFM_ACTIVE */
	int			mii_valid;	/* IFM_AVALID */
	enum re_media		mii_media_active;
	int			mii_fdx;
	/* what the PHY last reported (OpenBSD: mii_softc's copy, compared in mii_phy_update) */
	enum re_media		mii_last_media;
	int			mii_last_fdx;
	int			mii_last_active;

	/* calls into the IOKit side */
	void			*sc_ctx;
	void			(*sc_input)(void *ctx, const uint8_t *data, int len, int csum);
	void			(*sc_txdone)(void *ctx);
	void			(*sc_busmaster)(void *ctx, int on);	/* may the chip read and write memory by itself? */
	void			(*sc_ierror)(void *ctx);
	void			(*sc_oerror)(void *ctx, int collisions);
};

/* seconds a queued frame may stand still before the chip is reset */
#define RE_TX_TIMEOUT	5

/* at the start of every call that waits: the card may keep it this many milliseconds; 0: the card no longer answers */
int	re_gone(struct rl_softc *);
static inline int re_begin(struct rl_softc *sc, uint32_t ms)
{
	sc->sc_card.alive = (volatile uint32_t *)(sc->rl_regs + RL_TXCFG);
	return (anaBegin(&sc->sc_card, ms) && !re_gone(sc));
}
#define DELAY(us)	anaWait(&sc->sc_card, (us))

/* re.cpp */
int	re_attach(struct rl_softc *);
void	re_reset(struct rl_softc *);
int	re_init(struct rl_softc *);
int	re_gone(struct rl_softc *);
void	re_fault(struct rl_softc *);
int	re_recover(struct rl_softc *);
void	re_stop(struct rl_softc *);
void	re_phy_off(struct rl_softc *);
void	re_iff(struct rl_softc *);
int	re_intr(struct rl_softc *);
int	re_unserved(struct rl_softc *);
int	re_rxeof(struct rl_softc *);
int	re_txeof(struct rl_softc *);
int	re_encap(struct rl_softc *, unsigned int, int, int);
void	re_txstart(struct rl_softc *);
void	re_tick(struct rl_softc *);
int	re_tx_free(struct rl_softc *);
int	re_stats_read(struct rl_softc *);
int	re_wol(struct rl_softc *, int);
void	re_setup_intr(struct rl_softc *, int, int);
int	re_gmii_readreg(struct rl_softc *, int, int);
void	re_gmii_writereg(struct rl_softc *, int, int, int);
void	re_miibus_statchg(struct rl_softc *);

/* re_pci.cpp */
void	re_pci_setup(struct rl_softc *, int msi, int pcie_offset,
	    uint16_t (*cfg_read16)(void *, int), void (*cfg_write16)(void *, int, uint16_t), void *cfg_ctx);
int	re_tx_csum_in_sw(struct rl_softc *, int, int);

/* rgephy.cpp */
#define MII_POLLSTAT		1
#define MII_MEDIACHG		2
#define MII_TICK		3
void	rgephy_attach(struct rl_softc *);
int	rgephy_service(struct rl_softc *, int);
void	rgephy_status(struct rl_softc *);
void	mii_phy_reset(struct rl_softc *);

/* register access (OpenBSD: CSR_* over bus_space) */
#define CSR_WRITE_4(sc, csr, val) (*(volatile uint32_t *)((sc)->rl_regs + (csr)) = (val))
#define CSR_WRITE_2(sc, csr, val) (*(volatile uint16_t *)((sc)->rl_regs + (csr)) = (val))
#define CSR_WRITE_1(sc, csr, val) (*(volatile uint8_t *)((sc)->rl_regs + (csr)) = (val))
#define CSR_READ_4(sc, csr)	(*(volatile uint32_t *)((sc)->rl_regs + (csr)))
#define CSR_READ_2(sc, csr)	(*(volatile uint16_t *)((sc)->rl_regs + (csr)))
#define CSR_READ_1(sc, csr)	(*(volatile uint8_t *)((sc)->rl_regs + (csr)))
#define CSR_SETBIT_1(sc, offset, val) CSR_WRITE_1(sc, offset, CSR_READ_1(sc, offset) | (val))
#define CSR_CLRBIT_1(sc, offset, val) CSR_WRITE_1(sc, offset, CSR_READ_1(sc, offset) & ~(val))

#endif /* ANATHEMA_RE_VAR_H */
