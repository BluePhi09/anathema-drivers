/*	$OpenBSD: if_mskvar.h,v 1.16 2022/01/10 04:47:53 dlg Exp $	*/
/*	$NetBSD: if_skvar.h,v 1.6 2005/05/30 04:35:22 christos Exp $	*/

/*-
 * Copyright (c) 2003 The NetBSD Foundation, Inc.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE NETBSD FOUNDATION, INC. AND CONTRIBUTORS
 * ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED
 * TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE FOUNDATION OR CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */
/*	$OpenBSD: if_mskvar.h,v 1.16 2022/01/10 04:47:53 dlg Exp $	*/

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
 * $FreeBSD: /c/ncvs/src/sys/pci/if_skreg.h,v 1.9 2000/04/22 02:16:37 wpaul Exp $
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
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

/*
 * AnathemaMSK: the softc of OpenBSD's msk(4) (if_mskvar.h at the revision
 * above) for macOS 27's kernel, and the small environment OpenBSD's own
 * if_skreg.h, mii.h and eephyreg.h (carried unchanged next to this file)
 * need. What changed from if_mskvar.h:
 *  - mbufs and bus_dma maps are gone: every ring slot owns a fixed DMA
 *    buffer; frames are copied into it for transmit (by AnathemaMSK.cpp) and
 *    out of it on receive (sk_input);
 *  - struct device, arpcom, ifnet, mii_data, timeouts and kstat become plain
 *    fields and callbacks that AnathemaMSK.cpp services;
 *  - one port only (sk_if[1] stays NULL; the 88E8057, 88E8040 and 88E8056
 *    are single-port parts);
 *  - smaller rings (256 RX and TX list elements, a 1024-entry status list).
 * The constants at the end come from OpenBSD's miivar.h,v 1.38 and
 * miidevs.h,v 1.139 (NetBSD Foundation, 2-clause BSD).
 */
#ifndef ANATHEMA_MSK_VAR_H
#define ANATHEMA_MSK_VAR_H

#include <IOKit/IOLib.h>
#include <libkern/OSByteOrder.h>
#include <sys/errno.h>

/* ---- the OpenBSD environment if_skreg.h, mii.h and eephyreg.h expect */
typedef uint8_t u_int8_t;
typedef uint16_t u_int16_t;
typedef uint32_t u_int32_t;
typedef uint64_t u_int64_t;
typedef int bus_space_tag_t;
typedef volatile uint8_t *bus_space_handle_t;

#ifndef __packed
#define __packed __attribute__((__packed__))
#endif
#define ETHER_ADDR_LEN		6
#define ETHER_HDR_LEN		14
#define ETHER_CRC_LEN		4
#define ETHER_MIN_LEN		64
#define ETHER_ALIGN		2
#ifndef MCLBYTES
#define MCLBYTES		2048
#endif

#define bus_space_read_4(t, h, r)	(*(volatile uint32_t *)((h) + (r)))
#define bus_space_read_2(t, h, r)	(*(volatile uint16_t *)((h) + (r)))
#define bus_space_read_1(t, h, r)	(*(volatile uint8_t *)((h) + (r)))
#define bus_space_write_4(t, h, r, v)	(*(volatile uint32_t *)((h) + (r)) = (uint32_t)(v))
#define bus_space_write_2(t, h, r, v)	(*(volatile uint16_t *)((h) + (r)) = (uint16_t)(v))
#define bus_space_write_1(t, h, r, v)	(*(volatile uint8_t *)((h) + (r)) = (uint8_t)(v))

#define DELAY(us)		IODelay(us)
#define delay(us)		IODelay(us)
#define htole16(x)		OSSwapHostToLittleInt16(x)
#define htole32(x)		OSSwapHostToLittleInt32(x)
#define htole64(x)		OSSwapHostToLittleInt64(x)
#define letoh64(x)		OSSwapLittleToHostInt64(x)
#define lemtoh64(p)		letoh64(*(p))
#define nitems(a)		(sizeof(a) / sizeof((a)[0]))

#include "../shared/net_card.h"
#include "if_skreg.h"
#include "mii.h"
#include "eephyreg.h"

/* AnathemaMSK's ring sizes (if_skreg.h has 512/512/2048) */
#undef MSK_TX_RING_CNT
#undef MSK_RX_RING_CNT
#undef MSK_STATUS_RING_CNT
#define MSK_TX_RING_CNT		256
#define MSK_RX_RING_CNT		256
#define MSK_STATUS_RING_CNT	1024

/* every RX and TX ring slot owns one buffer of this size */
#define MSK_BUF_SIZE		2048
#define MSK_MAX_FRAME		1522	/* 1500 + header + VLAN tag; no jumbo frames */

#define SK_NTXSEG      30

/* ---- from miivar.h / miidevs.h */
#define MII_ANEGTICKS		5
#define MII_ANEGTICKS_GIGE	10
#define	MIIF_NOISOLATE		0x0002
#define	MIIF_NOLOOP		0x0004
#define	MIIF_DOINGAUTO		0x0008
#define	MIIF_HAVEFIBER		0x0020
#define	MIIF_HAVE_GTCR		0x0040
#define	MIIF_IS_1000X		0x0080
#define	MIIF_DOPAUSE		0x0100
#define	MIIF_FORCEANEG		0x0400
#define MII_OUI(id1, id2)	(((id1) << 6) | ((id2) >> 10))
#define MII_MODEL(id2)		(((id2) & IDR2_MODEL) >> 4)
#define MII_REV(id2)		((id2) & IDR2_REV)

#define	MII_OUI_MARVELL			0x005043
#define	MII_OUI_xxMARVELL		0x000ac2
#define	MII_MODEL_xxMARVELL_E1000_5	0x0002
#define	MII_MODEL_xxMARVELL_E1000_6	0x0003
#define	MII_MODEL_xxMARVELL_E1000_7	0x0005
#define	MII_MODEL_xxMARVELL_E1111	0x000c
#define	MII_MODEL_MARVELL_E1000_1	0x0000
#define	MII_MODEL_MARVELL_E1011		0x0002
#define	MII_MODEL_MARVELL_E1000_2	0x0003
#define	MII_MODEL_MARVELL_E1000S	0x0004
#define	MII_MODEL_MARVELL_E1000_3	0x0005
#define	MII_MODEL_MARVELL_E1000_4	0x0006
#define	MII_MODEL_MARVELL_E3082		0x0008
#define	MII_MODEL_MARVELL_E1112		0x0009
#define	MII_MODEL_MARVELL_E1149		0x000b
#define	MII_MODEL_MARVELL_E1111		0x000c
#define	MII_MODEL_MARVELL_E1512		0x001d
#define	MII_MODEL_MARVELL_E1116		0x0021
#define	MII_MODEL_MARVELL_E1118		0x0022
#define	MII_MODEL_MARVELL_E1116R	0x0024
#define	MII_MODEL_MARVELL_E3016		0x0026
#define	MII_MODEL_MARVELL_PHYG65G	0x0027
#define	MII_MODEL_MARVELL_E1545		0x002a

/* mii(4) commands */
#define MII_POLLSTAT		1
#define MII_MEDIACHG		2
#define MII_TICK		3
#define MII_DOWN		4

/* ifmedia, reduced to what msk(4) and eephy(4) look at */
enum msk_media { MSK_MEDIA_NONE = 0, MSK_MEDIA_AUTO, MSK_MEDIA_10, MSK_MEDIA_100, MSK_MEDIA_1000 };

/* ifnet flags that msk(4) tests */
#define IFF_UP			0x1
#define IFF_RUNNING		0x40
#define IFF_PROMISC		0x100
#define IFF_ALLMULTI		0x200

#define MSK_MAX_MCAST		64

/* ---- the softc */
struct msk_chain_data {
	/* sk_rx_mbuf/sk_tx_mbuf: a slot holds a posted buffer (RX) or the
	 * last LE of a frame in flight (TX) */
	uint8_t			 sk_rx_busy[MSK_RX_RING_CNT];
	uint8_t			 sk_tx_busy[MSK_TX_RING_CNT];

	unsigned int		 sk_rx_inuse;	/* if_rxr: buffers posted */

	unsigned int		 sk_tx_prod;
	unsigned int		 sk_tx_cons;
	uint32_t		 sk_tx_hiaddr;

	unsigned int		 sk_rx_prod;
	unsigned int		 sk_rx_cons;
	uint32_t		 sk_rx_hiaddr;
};

struct msk_ring_data {
	struct msk_tx_desc	sk_tx_ring[MSK_TX_RING_CNT];
	struct msk_rx_desc	sk_rx_ring[MSK_RX_RING_CNT];
};

#define MSK_TX_RING_ADDR(sc, i) \
    ((sc)->sk_ring_pa + offsetof(struct msk_ring_data, sk_tx_ring[(i)]))

#define MSK_RX_RING_ADDR(sc, i) \
    ((sc)->sk_ring_pa + offsetof(struct msk_ring_data, sk_rx_ring[(i)]))

#define SK_INC(x, y)	(x) = (x + 1) % y

struct sk_if_softc;

/* Softc for the Yukon-II controller. */
struct sk_softc {
	const char		*sk_dvname;
	bus_space_handle_t	sk_bhandle;	/* mapped BAR0 */
	bus_space_tag_t		sk_btag;	/* unused */
	u_int16_t		sk_product;	/* PCI device id */
	u_int8_t		sk_fibertype;
	u_int8_t		sk_type;
	u_int8_t		sk_rev;
	u_int8_t		sk_macs;	/* # of MACs */
	const char		*sk_name;
	const char		*sk_revstr;
	u_int32_t		sk_ramsize;	/* amount of RAM on NIC */
	u_int32_t		sk_intrmask;
	struct sk_if_softc	*sk_if[2];
	uint64_t		*sk_status_ring;
	uint64_t		 sk_status_pa;
	int			sk_status_idx;

	/* every wait ends when the chip is gone or the call's time is up (shared/net_card.h) */
	struct AnaCard		sk_card;
	int			sk_waitfails;	/* PHY accesses in a row the MAC never finished */
	bool			sk_waitsaid;	/* that is in the log */
	bool			sk_opsaid;	/* so is a status report of a kind nobody asked for */
	int			sk_wrong;	/* status reports that cannot be: which buffer is whose is not certain any more */
};

/* the PHY (mii_softc + mii_data of one eephy instance) */
struct msk_mii {
	int			mii_phy;	/* MDIO address, -1 when none */
	int			mii_model;
	int			mii_rev;
	const char		*mii_name;
	int			mii_flags;
	int			mii_capabilities;
	int			mii_extcapabilities;
	int			mii_ticks;
	int			mii_anegticks;
	/* ifmedia: what is selected and what the PHY reports */
	enum msk_media		mii_media_sel;
	int			mii_media_sel_fdx;
	enum msk_media		mii_media_active;	/* NONE while unresolved */
	int			mii_fdx;
	int			mii_link;		/* IFM_ACTIVE */
	int			mii_master;
	int			mii_flow;
	/* what mii_phy_update compares against */
	enum msk_media		mii_last_media;
	int			mii_last_fdx;
	int			mii_last_link;
};

/* Softc for each logical interface */
struct sk_if_softc {
	const char		*sk_dvname;
	u_int8_t		sk_enaddr[ETHER_ADDR_LEN];
	struct msk_mii		sk_mii;
	u_int8_t		sk_port;	/* port # on controller */
	u_int32_t		sk_rx_ramstart;
	u_int32_t		sk_rx_ramend;
	u_int32_t		sk_tx_ramstart;
	u_int32_t		sk_tx_ramend;
	int			sk_pktlen;
	int			sk_link;
	struct msk_chain_data	sk_cdata;
	struct msk_ring_data	*sk_rdata;
	uint64_t		 sk_ring_pa;
	struct sk_softc		*sk_softc;	/* parent controller */

	/* the per-slot frame buffers */
	uint8_t			*sk_rx_buf;
	uint64_t		 sk_rx_buf_pa;
	uint8_t			*sk_tx_buf;
	uint64_t		 sk_tx_buf_pa;

	/* the bits of struct ifnet msk(4) uses */
	int			if_flags;
	void			(*sk_busmaster)(void *ctx, int on);	/* PCI bus mastering: on only while the chip has our addresses */
	int			sk_mcast_cnt;	/* 0 with IFF_ALLMULTI */
	u_int8_t		sk_mcast[MSK_MAX_MCAST][ETHER_ADDR_LEN];

	/* AnathemaMSK.cpp's side */
	void			*sk_ctx;
	void			(*sk_input)(void *ctx, const uint8_t *data, int len);
	void			(*sk_txdone)(void *ctx);
	void			(*sk_ierror)(void *ctx);
	int			 sk_rx_count;	/* frames handed up by the last msk_intr */
};

/* msk.cpp */
int	mskc_attach(struct sk_softc *);
int	mskc_reset(struct sk_softc *);
int	msk_takes_writes(struct sk_softc *);
int	msk_reported(struct sk_softc *, int);
int	msk_reports_lost(struct sk_softc *);
int	msk_frame_waits(struct sk_if_softc *);
int	msk_attach(struct sk_softc *, struct sk_if_softc *);
void	msk_reset(struct sk_if_softc *);
int	msk_intr_filter(struct sk_softc *);
int	msk_intr(struct sk_softc *);
int	msk_init(struct sk_if_softc *);
void	msk_stop(struct sk_if_softc *, int);
void	msk_iff(struct sk_if_softc *);
void	msk_set_lladdr(struct sk_if_softc *);
void	msk_tick(struct sk_if_softc *);
void	msk_fill_rx_tick(struct sk_if_softc *);
unsigned int msk_tx_free(struct sk_if_softc *);
unsigned int msk_encap(struct sk_if_softc *, uint32_t, unsigned int, unsigned int *);
void	msk_txstart(struct sk_if_softc *, uint32_t);
int	msk_miibus_readreg(struct sk_if_softc *, int, int);
void	msk_miibus_writereg(struct sk_if_softc *, int, int, int);
void	msk_miibus_statchg(struct sk_if_softc *);
void	msk_mediachg(struct sk_if_softc *);

/* eephy.cpp */
#define MSK_DEAD_WAITS	8	/* this many PHY accesses in a row without an answer: the chip needs a reset */
int	eephy_attach(struct sk_if_softc *);
void	eephy_reset(struct sk_if_softc *);
int	eephy_service(struct sk_if_softc *, int);

#define PHY_READ(sc, reg)	msk_miibus_readreg((sc), (sc)->sk_mii.mii_phy, (reg))
#define PHY_WRITE(sc, reg, val)	msk_miibus_writereg((sc), (sc)->sk_mii.mii_phy, (reg), (val))

#endif /* ANATHEMA_MSK_VAR_H */
