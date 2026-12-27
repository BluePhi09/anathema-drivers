/*
 * Portions from OpenBSD's sys/dev/pci/if_rgereg.h:
 *	$OpenBSD: if_rgereg.h,v 1.23 2026/12/10 08:57:53 kevlo Exp $
 *
 * Copyright (c) 2019, 2020, 2023-2026 Kevin Lo <kevlo@openbsd.org>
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
 * AnathemaRGE's softc. The chip-facing fields keep OpenBSD's struct rge_softc names; what OpenBSD keeps in
 * mbufs, bus_dma maps, ifnet, ifmedia and the firmware file is replaced by fixed DMA buffers, plain fields and
 * the firmware tables compiled in (rge_fw.h, fetched at build time), which the IOKit side (AnathemaRGE.cpp)
 * fills in and reads.
 */
#ifndef ANATHEMA_RGE_VAR_H
#define ANATHEMA_RGE_VAR_H

#include <stdint.h>
#include <sys/types.h>
#include <sys/cdefs.h>
#ifndef __packed
#define __packed		__attribute__((__packed__))
#endif
#ifndef __aligned
#define __aligned(x)		__attribute__((__aligned__(x)))
#endif

#define ETHER_ADDR_LEN		6
#define ETHER_HDR_LEN		14
#define ETHER_CRC_LEN		4
#define ETHER_VLAN_ENCAP_LEN	4
#define ETHER_MIN_LEN		64
#define ETHERMTU		1500

/* rge_mac_type and the descriptor/register definitions */
#include "if_rgereg.h"
#include "../shared/net_card.h"

/* Ring sizes and buffers: OpenBSD uses 1024-entry rings with an mbuf cluster per RX slot; here every slot owns a
 * fixed 2 KB DMA buffer that frames are copied through. 1024 receive slots hold 5 ms of full frames at 2.5 Gbit/s
 * (256 held 1.2 ms, less than the work loop can be kept waiting on a busy machine); transmit has the output queue
 * behind it. */
#define RGE_TX_CNT		256
#define RGE_RX_CNT		1024
#define RGE_BUF_SIZE		2048
#define RGE_RX_PAGES		(RGE_RX_CNT * RGE_BUF_SIZE / 4096)
#define RGE_MAX_FRAME		(ETHERMTU + ETHER_HDR_LEN + ETHER_VLAN_ENCAP_LEN)
#define RGE_MAX_MCAST		64

/* media, standing in for ifmedia */
enum rge_media { RGE_MEDIA_AUTO, RGE_MEDIA_10, RGE_MEDIA_100, RGE_MEDIA_1000, RGE_MEDIA_2500, RGE_MEDIA_5000 };

/* receive checksum results handed to the IOKit side */
#define RGE_RXCSUM_IP4		0x01	/* IPv4 header checked */
#define RGE_RXCSUM_IP4_OK	0x02
#define RGE_RXCSUM_L4		0x04	/* TCP or UDP over IPv4/IPv6 checked */
#define RGE_RXCSUM_L4_OK	0x08
#define RGE_RXCSUM_TCP		0x10
#define RGE_RXCSUM_UDP		0x20
#define RGE_RXCSUM_IP6		0x40

struct rge_softc {
	struct {
		const char	*dv_xname;	/* "AnathemaRGE", for the log lines OpenBSD prints */
	} sc_dev;
	volatile uint8_t	*rge_regs;	/* mapped register BAR */
	enum rge_mac_type	rge_type;
	uint32_t		rge_hwrev;
	const char		*rge_chipname;
	uint32_t		rge_flags;
#define RGE_FLAG_RXDESCV2	0x00000001
#define RGE_FLAG_TXDESCV2	0x00000002
#define RGE_FLAG_MSI		0x00000004
#define RGE_FLAG_MULTIVEC	0x00000008

	/* the firmware tables (OpenBSD: rge_loadfirmware) */
	const struct rge_pair	*rge_macp;
	const struct rge_pair	*rge_phyp;
	int			rge_nmac;
	int			rge_nphy;
	uint16_t		rge_rcodever;
	int			rge_rcodefound;	/* that version as the driver first found it, -1 before */
	uint16_t		rge_rcodewant;	/* the one this driver loads, 0: it loads none for this chip */
	uint16_t		rge_rcodenow;	/* and as read back after the setup */
	uint64_t		rge_mcodever;	/* MAC microcode version (rge_mac_config_mcu) */

	uint32_t		rge_intrs;
	int			rge_timerintr;
#define RGE_IMTYPE_NONE		0
#define RGE_IMTYPE_SIM		1

	/* interface state (OpenBSD: ifnet) */
	uint8_t			sc_enaddr[ETHER_ADDR_LEN];
	int			sc_running;	/* IFF_RUNNING */
	int			sc_promisc;	/* IFF_PROMISC */
	int			sc_allmulti;	/* IFF_ALLMULTI */
	int			sc_timer;	/* if_timer, the TX watchdog */
	volatile int		sc_masked;	/* the filter has masked the interrupts for this pass */
	int			sc_linkchg;	/* rge_intr saw a link change: the IOKit side reads the link and clears it */
	uint32_t		sc_linkintrs;	/* how many times it saw one */
	int			sc_link;	/* link state as rge_link_state last saw it */
	enum rge_media		sc_media;	/* the selected medium */
	int			sc_media_fdx;
	uint32_t		sc_mcast_cnt;
	uint8_t			sc_mcast[RGE_MAX_MCAST][ETHER_ADDR_LEN];

	/* rings: one TX and one RX queue of 32-byte descriptors (OpenBSD: rge_queues) */
	struct rge_tx_desc	*rge_tx_list;
	uint64_t		rge_tx_list_pa;
	struct rge_rx_desc	*rge_rx_list;
	uint64_t		rge_rx_list_pa;
	uint8_t			*rge_tx_buf;
	uint64_t		rge_tx_buf_pa;
	uint8_t			*rge_rx_buf;
	uint64_t		rge_rx_page_pa[RGE_RX_PAGES];	/* 2 MB in one physical piece may not exist */
	int			rge_txq_prodidx;
	int			rge_txq_considx;
	int			rge_rxq_considx;
	int			rge_rx_frag;	/* inside a frame that spans descriptors: drop to its end */

	/* tally counters (OpenBSD: kstat) */
	struct rge_stats	*rge_stats;
	uint64_t		rge_stats_pa;

	/* calls into the IOKit side */
	void			*sc_ctx;
	void			(*sc_input)(void *ctx, const uint8_t *data, int len, int csum, int vtag);
	void			(*sc_txdone)(void *ctx);
	void			(*sc_busmaster)(void *ctx, int on);	/* PCI bus mastering: on only while the chip has our addresses */
	void			(*sc_ierror)(void *ctx);
	void			(*sc_oerror)(void *ctx, int collisions);
	void			(*sc_random)(void *buf, unsigned len);
	uint32_t		(*sc_cfg_read32)(void *ctx, int off);
	void			(*sc_cfg_write32)(void *ctx, int off, uint32_t val);
	void			*sc_cfg_ctx;
	int			sc_waitfails;	/* accesses of this setup that never ended: see rge_dead */
	int			sc_goneSaid;	/* the log has the line about it */
	uint32_t		sc_idleintrs;	/* interrupts without work, in a row */
	struct AnaCard		sc_card;	/* how long a call may still wait, and when to set a stopped chip up again */
	int			sc_pcie_off;	/* PCI Express capability, 0 if none */
};

/* the PHY as it is now, for the log and the report (standard registers only): see rge_phy_state */
struct rge_phystate {
	uint32_t	id;		/* PHY identifier, registers 2 and 3 */
	uint16_t	physt;		/* the MAC's view of the link, RGE_PHYSTAT */
	uint16_t	bmsr;		/* basic status: 0x0004 link, 0x0020 negotiation finished */
	uint16_t	partner;	/* what the other end offers, 0: nobody answered */
	uint16_t	partner1g;	/* the same for gigabit */
};

/* interrupts that never arrive (AnathemaRGE.cpp's timer): see rge_lost_intr */
struct rge_lostintr {
	uint32_t	seen;		/* interrupts handled */
	uint32_t	last;		/* seen at the last check */
	uint32_t	missed;		/* checks in a row that found work nobody signalled */
	uint32_t	lossy;		/* the same, not in a row: RGE_LOSTINTR_COST each, less one per good check */
};
#define RGE_LOSTINTR_MAX	3
#define RGE_LOSTINTR_COST	16
#define RGE_LOSTINTR_LOSSY	64
static inline int rge_polling(const struct rge_lostintr *l) {
	return l->missed >= RGE_LOSTINTR_MAX || l->lossy >= RGE_LOSTINTR_LOSSY;
}

static inline uint64_t rge_rx_slot_pa(const struct rge_softc *sc, int i) {
	return sc->rge_rx_page_pa[i / 2] + (uint64_t)(i & 1) * RGE_BUF_SIZE;
}

/* rge.cpp */
int rge_begin(struct rge_softc *sc, uint32_t ms);
/* A PHY, CSI or EPHY access that never ends takes 20 ms, and a setup makes thousands of them. After this many in one setup
 * the chip counts as dead: the rest return at once and rge_init fails. */
#define RGE_DEAD_WAITS	8
static inline int rge_dead(const struct rge_softc *sc) { return sc->sc_waitfails >= RGE_DEAD_WAITS; }
/* interrupts in a row that brought nothing: more than this is a stuck status bit, off until the next tick. In a row: with
 * moderation by the chip's timer every second one is empty on a healthy link */
#define RGE_IDLE_INTRS	200
/* seconds a queued frame may stand still before the chip is reset */
#define RGE_TX_TIMEOUT	5

int	rge_known(uint32_t hwrev);
int	rge_power_up(uint32_t (*rd)(void *, int), void (*wr)(void *, int, uint32_t), void *ctx, int pm);
int	rge_lost_intr(struct rge_softc *, struct rge_lostintr *);
int	rge_attach(struct rge_softc *);
int	rge_init(struct rge_softc *);
int	rge_gone(struct rge_softc *);
void	rge_fault(struct rge_softc *);
int	rge_recover(struct rge_softc *);
void	rge_stop(struct rge_softc *);
void	rge_phy_off(struct rge_softc *);
void	rge_iff(struct rge_softc *);
int	rge_intr(struct rge_softc *);
int	rge_rxeof(struct rge_softc *);
uint32_t rge_rx_word(struct rge_softc *, int i);
int	rge_txeof(struct rge_softc *);
int	rge_encap(struct rge_softc *, int idx, int len);
void	rge_txstart(struct rge_softc *);
int	rge_tx_free(struct rge_softc *);
int	rge_ifmedia_upd(struct rge_softc *);
int	rge_get_link_status(struct rge_softc *);
int	rge_link_speed(struct rge_softc *, int *fdx);
void	rge_phy_state(struct rge_softc *, struct rge_phystate *);
void	rge_tick(struct rge_softc *);
int	rge_stats_read(struct rge_softc *);

/* register access (OpenBSD: bus_space over the BAR); tests/ puts a simulated chip in its place */
#ifdef RGE_HOST_TEST
#include "tests/fakechip.h"
#else
#define RGE_WRITE_4(sc, reg, val) (*(volatile uint32_t *)((sc)->rge_regs + (reg)) = (val))
#define RGE_WRITE_2(sc, reg, val) (*(volatile uint16_t *)((sc)->rge_regs + (reg)) = (val))
#define RGE_WRITE_1(sc, reg, val) (*(volatile uint8_t *)((sc)->rge_regs + (reg)) = (val))
#define RGE_READ_4(sc, reg)	(*(volatile uint32_t *)((sc)->rge_regs + (reg)))
#define RGE_READ_2(sc, reg)	(*(volatile uint16_t *)((sc)->rge_regs + (reg)))
#define RGE_READ_1(sc, reg)	(*(volatile uint8_t *)((sc)->rge_regs + (reg)))
#endif

#endif /* ANATHEMA_RGE_VAR_H */
