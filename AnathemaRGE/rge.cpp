/*	$OpenBSD: if_rge.c,v 1.53 2026/12/16 00:50:15 kevlo Exp $	*/

/*
 * Copyright (c) 2019, 2020, 2023-2026
 *	Kevin Lo <kevlo@openbsd.org>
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
 * AnathemaRGE: OpenBSD's sys/dev/pci/if_rge.c at the revision above, ported to macOS 27's kernel, for the RTL8125
 * family (RTL8125A, RTL8125B, RTL8125BP, RTL8125D: MAC_R25, MAC_R25B, MAC_R25BP, MAC_R25D_1/2) and the RTL8126 (MAC_R26_1/2: its own
 * functions are in rge_r26.cpp, its branches of the shared ones are here as in if_rge.c). The chip handling
 * (reset, OOB exit, MAC and PHY microcode, EPHY and PHY configuration, init, stop, filters, interrupt moderation
 * with the timer,
 * descriptor handling, media) follows if_rge.c function by function; the first half of this file is if_rge.c's
 * text with only the 8127 branches taken out. What changed:
 *  - mbufs and bus_dma maps: every ring slot owns a fixed 2 KB DMA buffer; frames are copied into it for transmit
 *    (by the IOKit side) and out of it on receive (sc_input). One descriptor per frame, 32-byte descriptors
 *    (rge(4)'s "v1" format for these chips; the RTL8126 uses rge(4)'s 16-byte "v2" format, RGE_FLAG_TXDESCV2 and RGE_FLAG_RXDESCV2,
 *    in
 *    the same DMA blocks), 256-entry rings.
 *  - the firmware file (rge_loadfirmware) is replaced by tables compiled in: rge_fw.h, which fetch_firmware.py
 *    makes at build time from OpenBSD's rgemcode.h (Realtek's data, pinned revision and hash, never committed).
 *  - ifnet/ifqueue/ifmedia/kstat/timeout calls become fields and callbacks in struct rge_softc that
 *    AnathemaRGE.cpp services; locking is IOKit's work loop, so the spl/barrier calls are gone.
 *  - no TSO, no transmit checksum offload, no RSS or multiple queues, no wake-on-LAN, no SFP (8127ATF).
 */

#include <IOKit/IOLib.h>
#include <libkern/OSByteOrder.h>
#include <string.h>
#include "rge_var.h"
#include "rge_fw.h"

#define DELAY(us)		anaWait(&sc->sc_card, (us))
#define printf			IOLog
#define nitems(a)		(sizeof(a) / sizeof((a)[0]))
#ifndef MIN
#define MIN(a, b)		((a) < (b) ? (a) : (b))
#endif
#ifndef MAX
#define MAX(a, b)		((a) > (b) ? (a) : (b))
#endif
#define htole16(x)		OSSwapHostToLittleInt16(x)
#define htole32(x)		OSSwapHostToLittleInt32(x)
#define htole64(x)		OSSwapHostToLittleInt64(x)
#define letoh16(x)		OSSwapLittleToHostInt16(x)
#define letoh32(x)		OSSwapLittleToHostInt32(x)
#define swap32(x)		OSSwapInt32(x)
#define swap16(x)		OSSwapInt16(x)
#define ETIMEDOUT		60
#define ENXIO			6

int		rge_reset(struct rge_softc *);
int		rge_chipinit(struct rge_softc *);
void		rge_set_phy_power(struct rge_softc *, int);
void		rge_mac_config_mcu(struct rge_softc *, enum rge_mac_type);
void		rge_ephy_config(struct rge_softc *);
void		rge_ephy_config_mac_r25(struct rge_softc *);
void		rge_ephy_config_mac_r25b(struct rge_softc *);
int		rge_phy_config(struct rge_softc *);
void		rge_phy_config_mac_r25(struct rge_softc *);
void		rge_phy_config_mac_r25b(struct rge_softc *);
void		rge_phy_config_mac_r25bp(struct rge_softc *);
void		rge_phy_config_mac_r25d_1(struct rge_softc *);
void		rge_phy_config_mac_r25d_2(struct rge_softc *);
void		rge_phy_config_mcu(struct rge_softc *, uint16_t);
void		rge_set_macaddr(struct rge_softc *, const uint8_t *);
void		rge_get_macaddr(struct rge_softc *, uint8_t *);
void		rge_hw_init(struct rge_softc *);
int		rge_hw_reset(struct rge_softc *);
void		rge_disable_phy_ocp_pwrsave(struct rge_softc *);
void		rge_patch_phy_mcu(struct rge_softc *, int);
void		rge_config_imtype(struct rge_softc *, int);
void		rge_disable_aspm_clkreq(struct rge_softc *);
void		rge_disable_hw_im(struct rge_softc *);
void		rge_disable_sim_im(struct rge_softc *);
void		rge_setup_sim_im(struct rge_softc *);
void		rge_setup_intr(struct rge_softc *, int);
void		rge_switch_mcu_ram_page(struct rge_softc *, int);
int		rge_exit_oob(struct rge_softc *);
void		rge_write_csi(struct rge_softc *, uint32_t, uint32_t);
uint32_t	rge_read_csi(struct rge_softc *, uint32_t);
void		rge_write_mac_ocp(struct rge_softc *, uint16_t, uint16_t);
uint16_t	rge_read_mac_ocp(struct rge_softc *, uint16_t);
void		rge_write_ephy(struct rge_softc *, uint16_t, uint16_t);
uint16_t	rge_read_ephy(struct rge_softc *, uint16_t);
void		rge_write_phy(struct rge_softc *, uint16_t, uint16_t, uint16_t);
uint16_t	rge_read_phy(struct rge_softc *, uint16_t, uint16_t);
void		rge_write_phy_ocp(struct rge_softc *, uint16_t, uint16_t);
uint16_t	rge_read_phy_ocp(struct rge_softc *, uint16_t);
int		rge_rxstatus_mask(struct rge_softc *, int);
/* rge_r26.cpp */
uint16_t	rge_get_rx_fifo_empty_r26(struct rge_softc *);
uint16_t	rge_get_rx_fifo_full_r25(struct rge_softc *);
uint16_t	rge_get_rx_fifo_full_r26(struct rge_softc *);
void		rge_phy_config_mac_r26_1(struct rge_softc *);
void		rge_phy_config_mac_r26_2(struct rge_softc *);
static int	rge_good_macaddr(const uint8_t *);

/* MII registers rge(4) touches (OpenBSD dev/mii/mii.h) */
#define MII_BMCR		0x00
#define MII_BMSR		0x01
#define MII_PHYIDR1		0x02
#define MII_PHYIDR2		0x03
#define MII_ANAR		0x04
#define MII_ANLPAR		0x05
#define MII_100T2CR		0x09
#define MII_100T2SR		0x0a
#define BMCR_RESET		0x8000
#define BMCR_AUTOEN		0x1000
#define BMCR_PDOWN		0x0800
#define BMCR_STARTNEG		0x0200
#define ANAR_10			0x0020
#define ANAR_10_FD		0x0040
#define ANAR_TX			0x0080
#define ANAR_TX_FD		0x0100
#define ANAR_FC			0x0400
#define ANAR_PAUSE_ASYM		0x0800
#define GTCR_ADV_1000THDX	0x0100
#define GTCR_ADV_1000TFDX	0x0200

/* ---- if_rge.c, chip handling ---- */


int
rge_reset(struct rge_softc *sc)
{
	int i;

	RGE_CLRBIT_4(sc, RGE_RXCFG, RGE_RXCFG_ALLPHYS | RGE_RXCFG_INDIV |
	    RGE_RXCFG_MULTI | RGE_RXCFG_BROAD | RGE_RXCFG_RUNT |
	    RGE_RXCFG_ERRPKT);

	/* Enable RXDV gate. */
	RGE_SETBIT_1(sc, RGE_PPSW, 0x08);

	RGE_SETBIT_1(sc, RGE_CMD, RGE_CMD_STOPREQ);
	DELAY(200);

	for (i = 0; i < 3000; i++) {
		DELAY(50);
		if ((RGE_READ_1(sc, RGE_MCUCMD) & (RGE_MCUCMD_RXFIFO_EMPTY |
		    RGE_MCUCMD_TXFIFO_EMPTY)) == (RGE_MCUCMD_RXFIFO_EMPTY |
		    RGE_MCUCMD_TXFIFO_EMPTY))
			break;
	}
	if (sc->rge_type != MAC_R25) {
		for (i = 0; i < 3000; i++) {
			DELAY(50);
			if ((RGE_READ_2(sc, RGE_IM) & 0x0103) == 0x0103)
				break;
		}
	}

	RGE_WRITE_1(sc, RGE_CMD,
	    RGE_READ_1(sc, RGE_CMD) & (RGE_CMD_TXENB | RGE_CMD_RXENB));

	/* Soft reset. */
	RGE_WRITE_1(sc, RGE_CMD, RGE_CMD_RESET);

	for (i = 0; i < RGE_TIMEOUT; i++) {
		DELAY(100);
		if (!(RGE_READ_1(sc, RGE_CMD) & RGE_CMD_RESET))
			break;
	}
	if (i == RGE_TIMEOUT) {
		if (!rge_gone(sc))
			printf("%s: reset never completed!\n", sc->sc_dev.dv_xname);
		return (ETIMEDOUT);
	}

	return (0);
}

int
rge_chipinit(struct rge_softc *sc)
{
	int error;

	if ((error = rge_exit_oob(sc)) != 0)
		return (error);
	rge_set_phy_power(sc, 1);
	rge_hw_init(sc);

	error = rge_hw_reset(sc);

	return (error);
}

void
rge_set_phy_power(struct rge_softc *sc, int on)
{
	int i;

	if (on) {
		RGE_SETBIT_1(sc, RGE_PMCH, 0xc0);

		rge_write_phy(sc, 0, MII_BMCR, BMCR_AUTOEN);

		for (i = 0; i < RGE_TIMEOUT; i++) {
			if ((rge_read_phy_ocp(sc, 0xa420) & 0x0007) == 3)
				break;
			DELAY(1000);
		}
	} else {
		uint8_t pmch = RGE_READ_1(sc, RGE_PMCH), ppsw = RGE_READ_1(sc, RGE_PPSW);

		rge_write_phy(sc, 0, MII_BMCR, BMCR_AUTOEN | BMCR_PDOWN);
		/* one odd answer must not be written back */
		if (rge_dead(sc) || RGE_READ_1(sc, RGE_PMCH) != pmch || RGE_READ_1(sc, RGE_PPSW) != ppsw)
			return;
		RGE_WRITE_1(sc, RGE_PMCH, pmch & ~0x80);
		RGE_WRITE_1(sc, RGE_PPSW, ppsw & ~0x40);
	}
}

/* for sleep in D3, after rge_stop */
void
rge_phy_off(struct rge_softc *sc)
{
	if (rge_begin(sc, 100))
		rge_set_phy_power(sc, 0);
}

void
rge_ephy_config(struct rge_softc *sc)
{
	switch (sc->rge_type) {
	case MAC_R25:
		rge_ephy_config_mac_r25(sc);
		break;
	case MAC_R25B:
		rge_ephy_config_mac_r25b(sc);
		break;
	default:
		break;	/* Nothing to do. */
	}
}

void
rge_ephy_config_mac_r25(struct rge_softc *sc)
{
	uint16_t val;
	int i;

	for (i = 0; i < nitems(mac_r25_ephy); i++)
		rge_write_ephy(sc, mac_r25_ephy[i].reg, mac_r25_ephy[i].val);

	val = rge_read_ephy(sc, 0x002a) & ~0x7000;
	rge_write_ephy(sc, 0x002a, val | 0x3000);
	RGE_EPHY_CLRBIT(sc, 0x0019, 0x0040);
	RGE_EPHY_SETBIT(sc, 0x001b, 0x0e00);
	RGE_EPHY_CLRBIT(sc, 0x001b, 0x7000);
	rge_write_ephy(sc, 0x0002, 0x6042);
	rge_write_ephy(sc, 0x0006, 0x0014);
	val = rge_read_ephy(sc, 0x006a) & ~0x7000;
	rge_write_ephy(sc, 0x006a, val | 0x3000);
	RGE_EPHY_CLRBIT(sc, 0x0059, 0x0040);
	RGE_EPHY_SETBIT(sc, 0x005b, 0x0e00);
	RGE_EPHY_CLRBIT(sc, 0x005b, 0x7000);
	rge_write_ephy(sc, 0x0042, 0x6042);
	rge_write_ephy(sc, 0x0046, 0x0014);
}

void
rge_ephy_config_mac_r25b(struct rge_softc *sc)
{
	int i;

	for (i = 0; i < nitems(mac_r25b_ephy); i++)
		rge_write_ephy(sc, mac_r25b_ephy[i].reg, mac_r25b_ephy[i].val);
}

int
rge_phy_config(struct rge_softc *sc)
{
	uint16_t val = 0;
	int i;

	rge_ephy_config(sc);

	/* PHY reset. */
	rge_write_phy(sc, 0, MII_ANAR,
	    rge_read_phy(sc, 0, MII_ANAR) &
	    ~(ANAR_TX_FD | ANAR_TX | ANAR_10_FD | ANAR_10));
	rge_write_phy(sc, 0, MII_100T2CR,
	    rge_read_phy(sc, 0, MII_100T2CR) &
	    ~(GTCR_ADV_1000TFDX | GTCR_ADV_1000THDX));
	switch (sc->rge_type) {
	case MAC_R27:
	case MAC_R27ATF:
		val |= RGE_ADV_10000TFDX;
		/* fallthrough */
	case MAC_R26_1:
	case MAC_R26_2:
		val |= RGE_ADV_5000TFDX;
		/* fallthrough */
	default:
		val |= RGE_ADV_2500TFDX;
		break;
	}
	RGE_PHY_CLRBIT(sc, 0xa5d4, val);
	rge_write_phy(sc, 0, MII_BMCR, BMCR_RESET | BMCR_AUTOEN |
	    BMCR_STARTNEG);
	for (i = 0; i < 2500 && !rge_dead(sc); i++) {
		if (!(rge_read_phy(sc, 0, MII_BMCR) & BMCR_RESET))
			break;
		DELAY(1000);
	}
	if (rge_dead(sc))
		return (ETIMEDOUT);
	if (i == 2500) {
		printf("%s: PHY reset failed\n", sc->sc_dev.dv_xname);
		return (ETIMEDOUT);
	}

	/* Read ram code version. */
	rge_write_phy_ocp(sc, 0xa436, 0x801e);
	sc->rge_rcodever = rge_read_phy_ocp(sc, 0xa438);
	if (sc->rge_rcodefound < 0)
		sc->rge_rcodefound = sc->rge_rcodever;

	switch (sc->rge_type) {
	case MAC_R25:
		rge_phy_config_mac_r25(sc);
		break;
	case MAC_R25B:
		rge_phy_config_mac_r25b(sc);
		break;
	case MAC_R25BP:
		rge_phy_config_mac_r25bp(sc);
		break;
	case MAC_R25D_1:
		rge_phy_config_mac_r25d_1(sc);
		break;
	case MAC_R25D_2:
		rge_phy_config_mac_r25d_2(sc);
		break;
	case MAC_R26_1:
		rge_phy_config_mac_r26_1(sc);
		break;
	case MAC_R26_2:
		rge_phy_config_mac_r26_2(sc);
		break;
	default:
		break;	/* Can't happen: rge_attach takes only the 8125 and 8126 families. */
	}

	RGE_PHY_CLRBIT(sc, 0xa5b4, 0x8000);

	/* Disable EEE. */
	RGE_MAC_CLRBIT(sc, 0xe040, 0x0003);
	if (sc->rge_type == MAC_R25) {
		RGE_MAC_CLRBIT(sc, 0xeb62, 0x0006);
		RGE_PHY_CLRBIT(sc, 0xa432, 0x0010);
	} else if (sc->rge_type == MAC_R25B || sc->rge_type == MAC_R25BP ||
	    RGE_TYPE_R25D(sc))
		RGE_PHY_SETBIT(sc, 0xa432, 0x0010);

	RGE_PHY_CLRBIT(sc, 0xa5d0, RGE_TYPE_R27(sc) ? 0x000e : 0x0006);
	if (RGE_TYPE_R26(sc) || RGE_TYPE_R27(sc))
		RGE_PHY_CLRBIT(sc, 0xa6d4, 0x0003);
	else
		RGE_PHY_CLRBIT(sc, 0xa6d4, 0x0001);
	RGE_PHY_CLRBIT(sc, 0xa6d8, 0x0010);
	RGE_PHY_CLRBIT(sc, 0xa428, 0x0080);
	RGE_PHY_CLRBIT(sc, 0xa4a2, 0x0200);

	/* Disable advanced EEE. */
	RGE_MAC_CLRBIT(sc, 0xe052, 0x0001);
	RGE_PHY_CLRBIT(sc, 0xa442, 0x3000);
	RGE_PHY_CLRBIT(sc, 0xa430, 0x8000);

	return (0);
}

void
rge_phy_config_mac_r25(struct rge_softc *sc)
{
	uint16_t val;
	int i;
	static const uint16_t mac_cfg3_a438_value[] =
	    { 0x0043, 0x00a7, 0x00d6, 0x00ec, 0x00f6, 0x00fb, 0x00fd, 0x00ff,
	      0x00bb, 0x0058, 0x0029, 0x0013, 0x0009, 0x0004, 0x0002 };

	static const uint16_t mac_cfg3_b88e_value[] =
	    { 0xc091, 0x6e12, 0xc092, 0x1214, 0xc094, 0x1516, 0xc096, 0x171b,
	      0xc098, 0x1b1c, 0xc09a, 0x1f1f, 0xc09c, 0x2021, 0xc09e, 0x2224,
	      0xc0a0, 0x2424, 0xc0a2, 0x2424, 0xc0a4, 0x2424, 0xc018, 0x0af2,
	      0xc01a, 0x0d4a, 0xc01c, 0x0f26, 0xc01e, 0x118d, 0xc020, 0x14f3,
	      0xc022, 0x175a, 0xc024, 0x19c0, 0xc026, 0x1c26, 0xc089, 0x6050,
	      0xc08a, 0x5f6e, 0xc08c, 0x6e6e, 0xc08e, 0x6e6e, 0xc090, 0x6e12 };

	rge_phy_config_mcu(sc, RGE_MAC_R25_RCODE_VER);

	RGE_PHY_SETBIT(sc, 0xad4e, 0x0010);
	val = rge_read_phy_ocp(sc, 0xad16) & ~0x03ff;
	rge_write_phy_ocp(sc, 0xad16, val | 0x03ff);
	val = rge_read_phy_ocp(sc, 0xad32) & ~0x003f;
	rge_write_phy_ocp(sc, 0xad32, val | 0x0006);
	RGE_PHY_CLRBIT(sc, 0xac08, 0x1000);
	RGE_PHY_CLRBIT(sc, 0xac08, 0x0100);
	val = rge_read_phy_ocp(sc, 0xacc0) & ~0x0003;
	rge_write_phy_ocp(sc, 0xacc0, val | 0x0002);
	val = rge_read_phy_ocp(sc, 0xad40) & ~0x00e0;
	rge_write_phy_ocp(sc, 0xad40, val | 0x0040);
	val = rge_read_phy_ocp(sc, 0xad40) & ~0x0007;
	rge_write_phy_ocp(sc, 0xad40, val | 0x0004);
	RGE_PHY_CLRBIT(sc, 0xac14, 0x0080);
	RGE_PHY_CLRBIT(sc, 0xac80, 0x0300);
	val = rge_read_phy_ocp(sc, 0xac5e) & ~0x0007;
	rge_write_phy_ocp(sc, 0xac5e, val | 0x0002);
	rge_write_phy_ocp(sc, 0xad4c, 0x00a8);
	rge_write_phy_ocp(sc, 0xac5c, 0x01ff);
	val = rge_read_phy_ocp(sc, 0xac8a) & ~0x00f0;
	rge_write_phy_ocp(sc, 0xac8a, val | 0x0030);
	rge_write_phy_ocp(sc, 0xb87c, 0x8157);
	val = rge_read_phy_ocp(sc, 0xb87e) & ~0xff00;
	rge_write_phy_ocp(sc, 0xb87e, val | 0x0500);
	rge_write_phy_ocp(sc, 0xb87c, 0x8159);
	val = rge_read_phy_ocp(sc, 0xb87e) & ~0xff00;
	rge_write_phy_ocp(sc, 0xb87e, val | 0x0700);
	rge_write_phy_ocp(sc, 0xb87c, 0x80a2);
	rge_write_phy_ocp(sc, 0xb87e, 0x0153);
	rge_write_phy_ocp(sc, 0xb87c, 0x809c);
	rge_write_phy_ocp(sc, 0xb87e, 0x0153);

	rge_write_phy_ocp(sc, 0xa436, 0x81b3);
	for (i = 0; i < nitems(mac_cfg3_a438_value); i++)
		rge_write_phy_ocp(sc, 0xa438, mac_cfg3_a438_value[i]);
	for (i = 0; i < 25; i++)
		rge_write_phy_ocp(sc, 0xa438, 0);
	rge_write_phy_ocp(sc, 0xa436, 0x8257);
	rge_write_phy_ocp(sc, 0xa438, 0x020f);
	rge_write_phy_ocp(sc, 0xa436, 0x80ea);
	rge_write_phy_ocp(sc, 0xa438, 0x7843);

	rge_patch_phy_mcu(sc, 1);
	RGE_PHY_CLRBIT(sc, 0xb896, 0x0001);
	RGE_PHY_CLRBIT(sc, 0xb892, 0xff00);
	for (i = 0; i < nitems(mac_cfg3_b88e_value); i += 2) {
		rge_write_phy_ocp(sc, 0xb88e, mac_cfg3_b88e_value[i]);
		rge_write_phy_ocp(sc, 0xb890, mac_cfg3_b88e_value[i + 1]);
	}
	RGE_PHY_SETBIT(sc, 0xb896, 0x0001);
	rge_patch_phy_mcu(sc, 0);

	RGE_PHY_SETBIT(sc, 0xd068, 0x2000);
	rge_write_phy_ocp(sc, 0xa436, 0x81a2);
	RGE_PHY_SETBIT(sc, 0xa438, 0x0100);
	val = rge_read_phy_ocp(sc, 0xb54c) & ~0xff00;
	rge_write_phy_ocp(sc, 0xb54c, val | 0xdb00);
	RGE_PHY_CLRBIT(sc, 0xa454, 0x0001);
	RGE_PHY_SETBIT(sc, 0xa5d4, 0x0020);
	RGE_PHY_CLRBIT(sc, 0xad4e, 0x0010);
	RGE_PHY_CLRBIT(sc, 0xa86a, 0x0001);
	RGE_PHY_SETBIT(sc, 0xa442, 0x0800);
	RGE_PHY_SETBIT(sc, 0xa424, 0x0008);
}

void
rge_phy_config_mac_r25b(struct rge_softc *sc)
{
	uint16_t val;
	int i;

	rge_phy_config_mcu(sc, RGE_MAC_R25B_RCODE_VER);

	RGE_PHY_SETBIT(sc, 0xa442, 0x0800);
	val = rge_read_phy_ocp(sc, 0xac46) & ~0x00f0;
	rge_write_phy_ocp(sc, 0xac46, val | 0x0090);
	val = rge_read_phy_ocp(sc, 0xad30) & ~0x0003;
	rge_write_phy_ocp(sc, 0xad30, val | 0x0001);
	rge_write_phy_ocp(sc, 0xb87c, 0x80f5);
	rge_write_phy_ocp(sc, 0xb87e, 0x760e);
	rge_write_phy_ocp(sc, 0xb87c, 0x8107);
	rge_write_phy_ocp(sc, 0xb87e, 0x360e);
	rge_write_phy_ocp(sc, 0xb87c, 0x8551);
	val = rge_read_phy_ocp(sc, 0xb87e) & ~0xff00;
	rge_write_phy_ocp(sc, 0xb87e, val | 0x0800);
	val = rge_read_phy_ocp(sc, 0xbf00) & ~0xe000;
	rge_write_phy_ocp(sc, 0xbf00, val | 0xa000);
	val = rge_read_phy_ocp(sc, 0xbf46) & ~0x0f00;
	rge_write_phy_ocp(sc, 0xbf46, val | 0x0300);
	for (i = 0; i < 10; i++) {
		rge_write_phy_ocp(sc, 0xa436, 0x8044 + i * 6);
		rge_write_phy_ocp(sc, 0xa438, 0x2417);
	}
	RGE_PHY_SETBIT(sc, 0xa4ca, 0x0040);
	val = rge_read_phy_ocp(sc, 0xbf84) & ~0xe000;
	rge_write_phy_ocp(sc, 0xbf84, val | 0xa000);
	rge_write_phy_ocp(sc, 0xa436, 0x8170);
	val = rge_read_phy_ocp(sc, 0xa438) & ~0x2700;
	rge_write_phy_ocp(sc, 0xa438, val | 0xd800);
	rge_write_phy_ocp(sc, 0xb87c, 0x8015);
	RGE_PHY_SETBIT(sc, 0xb87e, 0x0100);
	rge_read_phy_ocp(sc, 0xb906);
	RGE_PHY_SETBIT(sc, 0xa424, 0x0008);
}

void
rge_phy_config_mac_r25bp(struct rge_softc *sc)
{
	uint16_t val;

	RGE_PHY_SETBIT(sc, 0xa442, 0x0800);
	rge_write_phy_ocp(sc, 0xa436, 0x8010);
	RGE_PHY_CLRBIT(sc, 0xa438, 0x0800);
	rge_write_phy_ocp(sc, 0xb87c, 0x8088);
	val = rge_read_phy_ocp(sc, 0xb87e) & ~0xff00;
	rge_write_phy_ocp(sc, 0xb87e, val | 0x9000);
	rge_write_phy_ocp(sc, 0xb87c, 0x808f);
	val = rge_read_phy_ocp(sc, 0xb87e) & ~0xff00;
	rge_write_phy_ocp(sc, 0xb87e, val | 0x9000);
	rge_write_phy_ocp(sc, 0xa436, 0x8174);
	val = rge_read_phy_ocp(sc, 0xa438) & ~0x2000;
	rge_write_phy_ocp(sc, 0xa438, val | 0x1800);
}

void
rge_phy_config_mac_r25d_1(struct rge_softc *sc)
{
	uint16_t val;
	int i;

	rge_phy_config_mcu(sc, RGE_MAC_R25D_1_RCODE_VER);

	RGE_PHY_SETBIT(sc, 0xa442, 0x0800);

	rge_patch_phy_mcu(sc, 1);
	RGE_PHY_SETBIT(sc, 0xbf96, 0x8000);
	val = rge_read_phy_ocp(sc, 0xbf94) & ~0x0007;
	rge_write_phy_ocp(sc, 0xbf94, val | 0x0005);
	val = rge_read_phy_ocp(sc, 0xbf8e) & ~0x3c00;
	rge_write_phy_ocp(sc, 0xbf8e, val | 0x2800);
	val = rge_read_phy_ocp(sc, 0xbcd8) & ~0xc000;
	rge_write_phy_ocp(sc, 0xbcd8, val | 0x4000);
	RGE_PHY_SETBIT(sc, 0xbcd8, 0xc000);
	val = rge_read_phy_ocp(sc, 0xbcd8) & ~0xc000;
	rge_write_phy_ocp(sc, 0xbcd8, val | 0x4000);
	val = rge_read_phy_ocp(sc, 0xbc80) & ~0x001f;
	rge_write_phy_ocp(sc, 0xbc80, val | 0x0004);
	RGE_PHY_SETBIT(sc, 0xbc82, 0xe000);
	RGE_PHY_SETBIT(sc, 0xbc82, 0x1c00);
	val = rge_read_phy_ocp(sc, 0xbc80) & ~0x001f;
	rge_write_phy_ocp(sc, 0xbc80, val | 0x0005);
	val = rge_read_phy_ocp(sc, 0xbc82) & ~0x00e0;
	rge_write_phy_ocp(sc, 0xbc82, val | 0x0040);
	RGE_PHY_SETBIT(sc, 0xbc82, 0x001c);
	RGE_PHY_CLRBIT(sc, 0xbcd8, 0xc000);
	val = rge_read_phy_ocp(sc, 0xbcd8) & ~0xc000;
	rge_write_phy_ocp(sc, 0xbcd8, val | 0x8000);
	RGE_PHY_CLRBIT(sc, 0xbcd8, 0xc000);
	RGE_PHY_CLRBIT(sc, 0xbd70, 0x0100);
	RGE_PHY_SETBIT(sc, 0xa466, 0x0002);
	rge_write_phy_ocp(sc, 0xa436, 0x836a);
	RGE_PHY_CLRBIT(sc, 0xa438, 0xff00);
	rge_patch_phy_mcu(sc, 0);

	rge_write_phy_ocp(sc, 0xb87c, 0x832c);
	val = rge_read_phy_ocp(sc, 0xb87e) & ~0xff00;
	rge_write_phy_ocp(sc, 0xb87e, val | 0x0500);
	val = rge_read_phy_ocp(sc, 0xb106) & ~0x0700;
	rge_write_phy_ocp(sc, 0xb106, val | 0x0100);
	val = rge_read_phy_ocp(sc, 0xb206) & ~0x0700;
	rge_write_phy_ocp(sc, 0xb206, val | 0x0200);
	val = rge_read_phy_ocp(sc, 0xb306) & ~0x0700;
	rge_write_phy_ocp(sc, 0xb306, val | 0x0300);
	rge_write_phy_ocp(sc, 0xb87c, 0x80cb);
	val = rge_read_phy_ocp(sc, 0xb87e) & ~0xff00;
	rge_write_phy_ocp(sc, 0xb87e, val | 0x0300);
	rge_write_phy_ocp(sc, 0xbcf4, 0x0000);
	rge_write_phy_ocp(sc, 0xbcf6, 0x0000);
	rge_write_phy_ocp(sc, 0xbc12, 0x0000);
	rge_write_phy_ocp(sc, 0xb87c, 0x844d);
	val = rge_read_phy_ocp(sc, 0xb87e) & ~0xff00;
	rge_write_phy_ocp(sc, 0xb87e, val | 0x0200);

	rge_write_phy_ocp(sc, 0xb87c, 0x8feb);
	val = rge_read_phy_ocp(sc, 0xb87e) & ~0xff00;
	rge_write_phy_ocp(sc, 0xb87e, val | 0x0100);
	rge_write_phy_ocp(sc, 0xb87c, 0x8fe9);
	val = rge_read_phy_ocp(sc, 0xb87e) & ~0xff00;
	rge_write_phy_ocp(sc, 0xb87e, val | 0x0600);

	val = rge_read_phy_ocp(sc, 0xac7e) & ~0x01fc;
	rge_write_phy_ocp(sc, 0xac7e, val | 0x00b4);
	rge_write_phy_ocp(sc, 0xb87c, 0x8105);
	val = rge_read_phy_ocp(sc, 0xb87e) & ~0xff00;
	rge_write_phy_ocp(sc, 0xb87e, val | 0x7a00);
	rge_write_phy_ocp(sc, 0xb87c, 0x8117);
	val = rge_read_phy_ocp(sc, 0xb87e) & ~0xff00;
	rge_write_phy_ocp(sc, 0xb87e, val | 0x3a00);
	rge_write_phy_ocp(sc, 0xb87c, 0x8103);
	val = rge_read_phy_ocp(sc, 0xb87e) & ~0xff00;
	rge_write_phy_ocp(sc, 0xb87e, val | 0x7400);
	rge_write_phy_ocp(sc, 0xb87c, 0x8115);
	val = rge_read_phy_ocp(sc, 0xb87e) & ~0xff00;
	rge_write_phy_ocp(sc, 0xb87e, val | 0x3400);
	RGE_PHY_CLRBIT(sc, 0xad40, 0x0030);
	val = rge_read_phy_ocp(sc, 0xad66) & ~0x000f;
	rge_write_phy_ocp(sc, 0xad66, val | 0x0007);
	val = rge_read_phy_ocp(sc, 0xad68) & ~0xf000;
	rge_write_phy_ocp(sc, 0xad68, val | 0x8000);
	val = rge_read_phy_ocp(sc, 0xad68) & ~0x0f00;
	rge_write_phy_ocp(sc, 0xad68, val | 0x0500);
	val = rge_read_phy_ocp(sc, 0xad68) & ~0x000f;
	rge_write_phy_ocp(sc, 0xad68, val | 0x0002);
	val = rge_read_phy_ocp(sc, 0xad6a) & ~0xf000;
	rge_write_phy_ocp(sc, 0xad6a, val | 0x7000);
	rge_write_phy_ocp(sc, 0xac50, 0x01e8);
	rge_write_phy_ocp(sc, 0xa436, 0x81fa);
	val = rge_read_phy_ocp(sc, 0xa438) & ~0xff00;
	rge_write_phy_ocp(sc, 0xa438, val | 0x5400);
	val = rge_read_phy_ocp(sc, 0xa864) & ~0x00f0;
	rge_write_phy_ocp(sc, 0xa864, val | 0x00c0);
	val = rge_read_phy_ocp(sc, 0xa42c) & ~0x00ff;
	rge_write_phy_ocp(sc, 0xa42c, val | 0x0002);
	rge_write_phy_ocp(sc, 0xa436, 0x80e1);
	val = rge_read_phy_ocp(sc, 0xa438) & ~0xff00;
	rge_write_phy_ocp(sc, 0xa438, val | 0x0f00);
	rge_write_phy_ocp(sc, 0xa436, 0x80de);
	val = rge_read_phy_ocp(sc, 0xa438) & ~0xf000;
	rge_write_phy_ocp(sc, 0xa438, val | 0x0700);
	RGE_PHY_SETBIT(sc, 0xa846, 0x0080);
	rge_write_phy_ocp(sc, 0xa436, 0x80ba);
	rge_write_phy_ocp(sc, 0xa438, 0x8a04);
	rge_write_phy_ocp(sc, 0xa436, 0x80bd);
	val = rge_read_phy_ocp(sc, 0xa438) & ~0xff00;
	rge_write_phy_ocp(sc, 0xa438, val | 0xca00);
	rge_write_phy_ocp(sc, 0xa436, 0x80b7);
	val = rge_read_phy_ocp(sc, 0xa438) & ~0xff00;
	rge_write_phy_ocp(sc, 0xa438, val | 0xb300);
	rge_write_phy_ocp(sc, 0xa436, 0x80ce);
	rge_write_phy_ocp(sc, 0xa438, 0x8a04);
	rge_write_phy_ocp(sc, 0xa436, 0x80d1);
	val = rge_read_phy_ocp(sc, 0xa438) & ~0xff00;
	rge_write_phy_ocp(sc, 0xa438, val | 0xca00);
	rge_write_phy_ocp(sc, 0xa436, 0x80cb);
	val = rge_read_phy_ocp(sc, 0xa438) & ~0xff00;
	rge_write_phy_ocp(sc, 0xa438, val | 0xbb00);
	rge_write_phy_ocp(sc, 0xa436, 0x80a6);
	rge_write_phy_ocp(sc, 0xa438, 0x4909);
	rge_write_phy_ocp(sc, 0xa436, 0x80a8);
	rge_write_phy_ocp(sc, 0xa438, 0x05b8);
	rge_write_phy_ocp(sc, 0xa436, 0x8200);
	val = rge_read_phy_ocp(sc, 0xa438) & ~0xff00;
	rge_write_phy_ocp(sc, 0xa438, val | 0x5800);
	rge_write_phy_ocp(sc, 0xa436, 0x8ff1);
	rge_write_phy_ocp(sc, 0xa438, 0x7078);
	rge_write_phy_ocp(sc, 0xa436, 0x8ff3);
	rge_write_phy_ocp(sc, 0xa438, 0x5d78);
	rge_write_phy_ocp(sc, 0xa436, 0x8ff5);
	rge_write_phy_ocp(sc, 0xa438, 0x7862);
	rge_write_phy_ocp(sc, 0xa436, 0x8ff7);
	val = rge_read_phy_ocp(sc, 0xa438) & ~0xff00;
	rge_write_phy_ocp(sc, 0xa438, val | 0x1400);

	rge_write_phy_ocp(sc, 0xa436, 0x814c);
	rge_write_phy_ocp(sc, 0xa438, 0x8455);
	rge_write_phy_ocp(sc, 0xa436, 0x814e);
	rge_write_phy_ocp(sc, 0xa438, 0x84a6);
	rge_write_phy_ocp(sc, 0xa436, 0x8163);
	val = rge_read_phy_ocp(sc, 0xa438) & ~0xff00;
	rge_write_phy_ocp(sc, 0xa438, val | 0x0600);
	rge_write_phy_ocp(sc, 0xa436, 0x816a);
	val = rge_read_phy_ocp(sc, 0xa438) & ~0xff00;
	rge_write_phy_ocp(sc, 0xa438, val | 0x0500);
	rge_write_phy_ocp(sc, 0xa436, 0x8171);
	val = rge_read_phy_ocp(sc, 0xa438) & ~0xff00;
	rge_write_phy_ocp(sc, 0xa438, val | 0x1f00);

	val = rge_read_phy_ocp(sc, 0xbc3a) & ~0x000f;
	rge_write_phy_ocp(sc, 0xbc3a, val | 0x0006);
	for (i = 0; i < 10; i++) {
		rge_write_phy_ocp(sc, 0xa436, 0x8064 + i * 3);
		RGE_PHY_CLRBIT(sc, 0xa438, 0x0700);
	}
	val = rge_read_phy_ocp(sc, 0xbfa0) & ~0xff70;
	rge_write_phy_ocp(sc, 0xbfa0, val | 0x5500);
	rge_write_phy_ocp(sc, 0xbfa2, 0x9d00);
	rge_write_phy_ocp(sc, 0xa436, 0x8165);
	val = rge_read_phy_ocp(sc, 0xa438) & ~0x0700;
	rge_write_phy_ocp(sc, 0xa438, val | 0x0200);

	rge_write_phy_ocp(sc, 0xa436, 0x8019);
	RGE_PHY_SETBIT(sc, 0xa438, 0x0100);
	rge_write_phy_ocp(sc, 0xa436, 0x8fe3);
	rge_write_phy_ocp(sc, 0xa438, 0x0005);
	rge_write_phy_ocp(sc, 0xa438, 0x0000);
	rge_write_phy_ocp(sc, 0xa438, 0x00ed);
	rge_write_phy_ocp(sc, 0xa438, 0x0502);
	rge_write_phy_ocp(sc, 0xa438, 0x0b00);
	rge_write_phy_ocp(sc, 0xa438, 0xd401);
	val = rge_read_phy_ocp(sc, 0xa438) & ~0xff00;
	rge_write_phy_ocp(sc, 0xa438, val | 0x2900);

	rge_write_phy_ocp(sc, 0xa436, 0x8018);
	val = rge_read_phy_ocp(sc, 0xa438) & ~0xff00;
	rge_write_phy_ocp(sc, 0xa438, val | 0x1700);

	rge_write_phy_ocp(sc, 0xa436, 0x815b);
	val = rge_read_phy_ocp(sc, 0xa438) & ~0xff00;
	rge_write_phy_ocp(sc, 0xa438, val | 0x1700);

	RGE_PHY_CLRBIT(sc, 0xa4e0, 0x8000);
	RGE_PHY_CLRBIT(sc, 0xa5d4, 0x0020);
	RGE_PHY_CLRBIT(sc, 0xa654, 0x0800);
	RGE_PHY_SETBIT(sc, 0xa430, 0x1001);
	RGE_PHY_SETBIT(sc, 0xa442, 0x0080);
}

void
rge_phy_config_mac_r25d_2(struct rge_softc *sc)
{
	uint16_t val;

	rge_phy_config_mcu(sc, RGE_MAC_R25D_2_RCODE_VER);

	RGE_PHY_SETBIT(sc, 0xa442, 0x0800);

	rge_patch_phy_mcu(sc, 1);
	val = rge_read_phy_ocp(sc, 0xbcd8) & ~0xc000;
	rge_write_phy_ocp(sc, 0xbcd8, val | 0x4000);
	RGE_PHY_SETBIT(sc, 0xbcd8, 0xc000);
	val = rge_read_phy_ocp(sc, 0xbcd8) & ~0xc000;
	rge_write_phy_ocp(sc, 0xbcd8, val | 0x4000);
	val = rge_read_phy_ocp(sc, 0xbc80) & ~0x001f;
	rge_write_phy_ocp(sc, 0xbc80, val | 0x0004);
	RGE_PHY_SETBIT(sc, 0xbc82, 0xe000);
	RGE_PHY_SETBIT(sc, 0xbc82, 0x1c00);
	val = rge_read_phy_ocp(sc, 0xbc80) & ~0x001f;
	rge_write_phy_ocp(sc, 0xbc80, val | 0x0005);
	val = rge_read_phy_ocp(sc, 0xbc82) & ~0x00e0;
	rge_write_phy_ocp(sc, 0xbc82, val | 0x0040);
	RGE_PHY_SETBIT(sc, 0xbc82, 0x001c);
	RGE_PHY_CLRBIT(sc, 0xbcd8, 0xc000);
	val = rge_read_phy_ocp(sc, 0xbcd8) & ~0xc000;
	rge_write_phy_ocp(sc, 0xbcd8, val | 0x8000);
	RGE_PHY_CLRBIT(sc, 0xbcd8, 0xc000);
	rge_patch_phy_mcu(sc, 0);

	val = rge_read_phy_ocp(sc, 0xac7e) & ~0x01fc;
	rge_write_phy_ocp(sc, 0xac7e, val | 0x00b4);
	rge_write_phy_ocp(sc, 0xb87c, 0x8105);
	val = rge_read_phy_ocp(sc, 0xb87e) & ~0xff00;
	rge_write_phy_ocp(sc, 0xb87e, val | 0x7a00);
	rge_write_phy_ocp(sc, 0xb87c, 0x8117);
	val = rge_read_phy_ocp(sc, 0xb87e) & ~0xff00;
	rge_write_phy_ocp(sc, 0xb87e, val | 0x3a00);
	rge_write_phy_ocp(sc, 0xb87c, 0x8103);
	val = rge_read_phy_ocp(sc, 0xb87e) & ~0xff00;
	rge_write_phy_ocp(sc, 0xb87e, val | 0x7400);
	rge_write_phy_ocp(sc, 0xb87c, 0x8115);
	val = rge_read_phy_ocp(sc, 0xb87e) & ~0xff00;
	rge_write_phy_ocp(sc, 0xb87e, val | 0x3400);
	rge_write_phy_ocp(sc, 0xb87c, 0x8feb);
	val = rge_read_phy_ocp(sc, 0xb87e) & ~0xff00;
	rge_write_phy_ocp(sc, 0xb87e, val | 0x0500);
	rge_write_phy_ocp(sc, 0xb87c, 0x8fea);
	val = rge_read_phy_ocp(sc, 0xb87e) & ~0xff00;
	rge_write_phy_ocp(sc, 0xb87e, val | 0x0700);
	rge_write_phy_ocp(sc, 0xb87c, 0x80d6);
	val = rge_read_phy_ocp(sc, 0xb87e) & ~0xff00;
	rge_write_phy_ocp(sc, 0xb87e, val | 0xef00);
	RGE_PHY_CLRBIT(sc, 0xa5d4, 0x0020);
	RGE_PHY_CLRBIT(sc, 0xa654, 0x0800);
	RGE_PHY_CLRBIT(sc, 0xa448, 0x0400);
	RGE_PHY_CLRBIT(sc, 0xa586, 0x0400);
	RGE_PHY_CLRBIT(sc, 0xa4e0, 0x8000);
	rge_write_phy_ocp(sc, 0xa436, 0x8155);
	val = rge_read_phy_ocp(sc, 0xa438) & ~0xff00;
	rge_write_phy_ocp(sc, 0xa438, val | 0x0200);
	rge_write_phy_ocp(sc, 0xa436, 0x815c);
	val = rge_read_phy_ocp(sc, 0xa438) & ~0xff00;
	rge_write_phy_ocp(sc, 0xa438, val | 0x0200);
	RGE_PHY_SETBIT(sc, 0xa430, 0x1001);
	RGE_PHY_SETBIT(sc, 0xa442, 0x0080);
}

void
rge_phy_config_mcu(struct rge_softc *sc, uint16_t rcodever)
{
	const struct rge_pair *phyp = sc->rge_phyp;

	sc->rge_rcodewant = rcodever;
	if (sc->rge_rcodever != rcodever) {
		int i;

		rge_patch_phy_mcu(sc, 1);

		if (sc->rge_type == MAC_R25) {
			rge_write_phy_ocp(sc, 0xa436, 0x8024);
			rge_write_phy_ocp(sc, 0xa438, 0x8601);
			rge_write_phy_ocp(sc, 0xa436, 0xb82e);
			rge_write_phy_ocp(sc, 0xa438, 0x0001);

			RGE_PHY_SETBIT(sc, 0xb820, 0x0080);

			for (i = 0; i < sc->rge_nphy; i++)
				rge_write_phy_ocp(sc, phyp[i].reg, phyp[i].val);

			RGE_PHY_CLRBIT(sc, 0xb820, 0x0080);

			rge_write_phy_ocp(sc, 0xa436, 0);
			rge_write_phy_ocp(sc, 0xa438, 0);
			RGE_PHY_CLRBIT(sc, 0xb82e, 0x0001);
			rge_write_phy_ocp(sc, 0xa436, 0x8024);
			rge_write_phy_ocp(sc, 0xa438, 0);
		} else if (sc->rge_type == MAC_R25B) {
			for (i = 0; i < sc->rge_nphy; i++)
				rge_write_phy_ocp(sc, phyp[i].reg, phyp[i].val);
		} else if (sc->rge_type == MAC_R25D_1) {
			for (i = 0; i < 2403; i++)
				rge_write_phy_ocp(sc, phyp[i].reg, phyp[i].val);
			rge_patch_phy_mcu(sc, 0);

			rge_patch_phy_mcu(sc, 1);
			for (; i < 2528; i++)
				rge_write_phy_ocp(sc, phyp[i].reg, phyp[i].val);
			rge_patch_phy_mcu(sc, 0);

			rge_patch_phy_mcu(sc, 1);
			for (; i < sc->rge_nphy; i++)
				rge_write_phy_ocp(sc, phyp[i].reg, phyp[i].val);
		} else if (sc->rge_type == MAC_R25D_2) {
			for (i = 0; i < 1358; i++)
				rge_write_phy_ocp(sc, phyp[i].reg, phyp[i].val);
			rge_patch_phy_mcu(sc, 0);

			rge_patch_phy_mcu(sc, 1);
			for (; i < sc->rge_nphy; i++)
				rge_write_phy_ocp(sc, phyp[i].reg, phyp[i].val);
		} else if (sc->rge_type == MAC_R26_1) {
			for (i = 0; i < 6989; i++)
				rge_write_phy_ocp(sc, phyp[i].reg, phyp[i].val);
			rge_patch_phy_mcu(sc, 0);

			rge_patch_phy_mcu(sc, 1);
			for (; i < sc->rge_nphy; i++)
				rge_write_phy_ocp(sc, phyp[i].reg, phyp[i].val);
		} else if (sc->rge_type == MAC_R26_2) {
			for (i = 0; i < sc->rge_nphy; i++)
				rge_write_phy_ocp(sc, phyp[i].reg, phyp[i].val);
		} else if (RGE_TYPE_R27(sc)) {
			for (i = 0; i < 4097; i++)
				rge_write_phy_ocp(sc, phyp[i].reg, phyp[i].val);
			rge_patch_phy_mcu(sc, 0);

			rge_patch_phy_mcu(sc, 1);
			for (; i < sc->rge_nphy; i++)
				rge_write_phy_ocp(sc, phyp[i].reg, phyp[i].val);
		}

		rge_patch_phy_mcu(sc, 0);

		/* Write ram code version. */
		rge_write_phy_ocp(sc, 0xa436, 0x801e);
		rge_write_phy_ocp(sc, 0xa438, rcodever);
	}
}

void
rge_set_macaddr(struct rge_softc *sc, const uint8_t *addr)
{
	RGE_SETBIT_1(sc, RGE_EECMD, RGE_EECMD_WRITECFG);
	RGE_WRITE_4(sc, RGE_MAC0,
	    addr[3] << 24 | addr[2] << 16 | addr[1] << 8 | addr[0]);
	RGE_WRITE_4(sc, RGE_MAC4,
	    addr[5] <<  8 | addr[4]);
	RGE_CLRBIT_1(sc, RGE_EECMD, RGE_EECMD_WRITECFG);
}

void
rge_get_macaddr(struct rge_softc *sc, uint8_t *addr)
{
	uint8_t live[ETHER_ADDR_LEN];
	uint32_t lo;
	uint16_t hi;
	int i;

	for (i = 0; i < ETHER_ADDR_LEN; i++)
		live[i] = RGE_READ_1(sc, RGE_MAC0 + i);

	lo = RGE_READ_4(sc, RGE_ADDR0);
	hi = RGE_READ_2(sc, RGE_ADDR1);
	memcpy(addr, &lo, 4);
	memcpy(addr + 4, &hi, 2);

	/* not in rge(4): a board whose address was never burned in, or is lost, still gets a usable one */
	if (!rge_good_macaddr(addr) && rge_good_macaddr(live)) {
		printf("%s: no permanent address in the chip, using the one the firmware set\n",
		    sc->sc_dev.dv_xname);
		memcpy(addr, live, ETHER_ADDR_LEN);
	} else if (!rge_good_macaddr(addr)) {
		printf("%s: no address in the chip, using a random one (it changes at every start)\n",
		    sc->sc_dev.dv_xname);
		sc->sc_random(addr, ETHER_ADDR_LEN);
		addr[0] = (addr[0] & 0xfe) | 0x02;	/* locally administered, not a group */
	}

	rge_set_macaddr(sc, addr);
}

static int
rge_good_macaddr(const uint8_t *a)
{
	return (!(a[0] & 0x01) && (a[0] | a[1] | a[2] | a[3] | a[4] | a[5]) != 0);
}

void
rge_hw_init(struct rge_softc *sc)
{
	uint16_t reg;

	rge_disable_aspm_clkreq(sc);
	RGE_CLRBIT_1(sc, 0xf1, 0x80);

	if (RGE_TYPE_R25D(sc))
		RGE_MAC_SETBIT(sc, 0xd434, 0x0002);

	/* Disable UPS. */
	RGE_MAC_CLRBIT(sc, 0xd40a, 0x0010);

	/* Disable MAC MCU. */
	rge_disable_aspm_clkreq(sc);
	rge_write_mac_ocp(sc, 0xfc48, 0);
	for (reg = 0xfc28; reg < 0xfc48; reg += 2)
		rge_write_mac_ocp(sc, reg, 0);
	DELAY(3000);
	rge_write_mac_ocp(sc, 0xfc26, 0);

	rge_mac_config_mcu(sc, sc->rge_type);

	/* Disable PHY power saving. */
	if (sc->rge_type == MAC_R25)
		rge_disable_phy_ocp_pwrsave(sc);

	/* Set PCIe uncorrectable error status. */
	sc->sc_cfg_write32(sc->sc_cfg_ctx, 0x108,
	    sc->sc_cfg_read32(sc->sc_cfg_ctx, 0x108) | 0x00100000);
}

int
rge_hw_reset(struct rge_softc *sc)
{
	int error;

	/* Disable interrupts */
	if (sc->rge_flags & RGE_FLAG_MULTIVEC) {
		RGE_WRITE_4(sc, RGE_IMR_CLR_V2, 0xffffffff);
		RGE_WRITE_4(sc, RGE_ISR_V2, 0xffffffff);
		if (sc->rge_type == MAC_R25BP || RGE_TYPE_R25D(sc) ||
		    RGE_TYPE_R27(sc)) {
			RGE_WRITE_4(sc, RGE_IMR_V4, 0xffffffff);
			RGE_WRITE_4(sc, RGE_ISR_V4, 0xffffffff);
		}
	} else {
		RGE_WRITE_4(sc, RGE_IMR, 0);
		RGE_WRITE_4(sc, RGE_ISR, RGE_READ_4(sc, RGE_ISR));
	}

	/* Clear timer interrupts. */
	RGE_WRITE_4(sc, RGE_TIMERINT0, 0);
	RGE_WRITE_4(sc, RGE_TIMERINT1, 0);
	RGE_WRITE_4(sc, RGE_TIMERINT2, 0);
	RGE_WRITE_4(sc, RGE_TIMERINT3, 0);

	error = rge_reset(sc);

	return (error);
}

void
rge_disable_phy_ocp_pwrsave(struct rge_softc *sc)
{
	if (rge_read_phy_ocp(sc, 0xc416) != 0x0500) {
		rge_patch_phy_mcu(sc, 1);
		rge_write_phy_ocp(sc, 0xc416, 0);
		rge_write_phy_ocp(sc, 0xc416, 0x0500);
		rge_patch_phy_mcu(sc, 0);
	}
}

void
rge_patch_phy_mcu(struct rge_softc *sc, int set)
{
	int i;

	if (set)
		RGE_PHY_SETBIT(sc, 0xb820, 0x0010);
	else
		RGE_PHY_CLRBIT(sc, 0xb820, 0x0010);

	for (i = 0; i < 1000; i++) {
		if (set) {
			if ((rge_read_phy_ocp(sc, 0xb800) & 0x0040) != 0)
				break;
		} else {
			if (!(rge_read_phy_ocp(sc, 0xb800) & 0x0040))
				break;
		}
		DELAY(100);
	}
	if (i == 1000 && !rge_dead(sc))
		printf("%s: timeout waiting to patch phy mcu\n",
		    sc->sc_dev.dv_xname);
}

void
rge_config_imtype(struct rge_softc *sc, int imtype)
{
	switch (imtype) {
	case RGE_IMTYPE_NONE:
		sc->rge_intrs = RGE_INTRS;
		break;
	case RGE_IMTYPE_SIM:
		sc->rge_intrs = RGE_INTRS_TIMER;
		break;
	default:
		printf("%s: unknown imtype %d\n", sc->sc_dev.dv_xname, imtype);
	}
}

void
rge_disable_aspm_clkreq(struct rge_softc *sc)
{
	int unlock = 1;

	if ((RGE_READ_1(sc, RGE_EECMD) & RGE_EECMD_WRITECFG) ==
	    RGE_EECMD_WRITECFG)
		unlock = 0;

	if (unlock)
		RGE_SETBIT_1(sc, RGE_EECMD, RGE_EECMD_WRITECFG);

	if (RGE_TYPE_R26(sc) || RGE_TYPE_R27(sc))
		RGE_CLRBIT_1(sc, RGE_INT_CFG0, 0x08);
	else
		RGE_CLRBIT_1(sc, RGE_CFG2, RGE_CFG2_CLKREQ_EN);
	RGE_CLRBIT_1(sc, RGE_CFG5, RGE_CFG5_PME_STS);

	if (unlock)
		RGE_CLRBIT_1(sc, RGE_EECMD, RGE_EECMD_WRITECFG);
}

void
rge_disable_hw_im(struct rge_softc *sc)
{
	RGE_WRITE_2(sc, RGE_IM, 0);
}

void
rge_disable_sim_im(struct rge_softc *sc)
{
	RGE_WRITE_4(sc, RGE_TIMERINT0, 0);
	sc->rge_timerintr = 0;
}

void
rge_setup_sim_im(struct rge_softc *sc)
{
	RGE_WRITE_4(sc, RGE_TIMERINT0, 0x2600);
	RGE_WRITE_4(sc, RGE_TIMERCNT, 1);
	sc->rge_timerintr = 1;
}

void
rge_setup_intr(struct rge_softc *sc, int imtype)
{
	rge_config_imtype(sc, imtype);

	/* Enable interrupts. */
	RGE_WRITE_4(sc, RGE_IMR, sc->rge_intrs);

	switch (imtype) {
	case RGE_IMTYPE_NONE:
		rge_disable_sim_im(sc);
		rge_disable_hw_im(sc);
		break;
	case RGE_IMTYPE_SIM:
		rge_disable_hw_im(sc);
		rge_setup_sim_im(sc);
		break;
	default:
		printf("%s: unknown imtype %d\n", sc->sc_dev.dv_xname, imtype);
	}
}

void
rge_switch_mcu_ram_page(struct rge_softc *sc, int page)
{
	uint16_t val;

	val = rge_read_mac_ocp(sc, 0xe446) & ~0x0003;
	val |= page;
	rge_write_mac_ocp(sc, 0xe446, val);
}

int
rge_exit_oob(struct rge_softc *sc)
{
	int error, i;

	/* Disable RealWoW. */
	rge_write_mac_ocp(sc, 0xc0bc, 0x00ff);

	if ((error = rge_reset(sc)) != 0)
		return (error);

	/* Disable OOB. */
	RGE_CLRBIT_1(sc, RGE_MCUCMD, RGE_MCUCMD_IS_OOB);

	RGE_MAC_CLRBIT(sc, 0xe8de, 0x4000);

	for (i = 0; i < 10; i++) {
		DELAY(100);
		if (RGE_READ_2(sc, RGE_TWICMD) & 0x0200)
			break;
	}

	if (RGE_TYPE_R26(sc)) {
		rge_write_mac_ocp(sc, 0xc0aa, rge_get_rx_fifo_empty_r26(sc));
		rge_write_mac_ocp(sc, 0xc0a6, rge_get_rx_fifo_full_r26(sc));
	} else {
		rge_write_mac_ocp(sc, 0xc0aa, 0x06be);
		rge_write_mac_ocp(sc, 0xc0a6, rge_get_rx_fifo_full_r25(sc));
	}
	rge_write_mac_ocp(sc, 0xc01e, 0x5555);

	for (i = 0; i < 10; i++) {
		DELAY(100);
		if (RGE_READ_2(sc, RGE_TWICMD) & 0x0200)
			break;
	}

	if (rge_read_mac_ocp(sc, 0xd42c) & 0x0100) {
		for (i = 0; i < RGE_TIMEOUT; i++) {
			if ((rge_read_phy_ocp(sc, 0xa420) & 0x0007) == 2)
				break;
			DELAY(1000);
		}
		RGE_MAC_CLRBIT(sc, 0xd42c, 0x0100);
		if (sc->rge_type != MAC_R25)
			RGE_PHY_CLRBIT(sc, 0xa466, 0x0001);
		RGE_PHY_CLRBIT(sc, 0xa468, 0x000a);
	}

	return (0);
}

/* at the start of every call that waits: the card may keep it this many milliseconds; 0: the card no longer answers */
int
rge_begin(struct rge_softc *sc, uint32_t ms)
{
#ifndef RGE_HOST_TEST
	sc->sc_card.alive = (volatile uint32_t *)(sc->rge_regs + RGE_TXCFG);
#endif
	return (anaBegin(&sc->sc_card, ms) && !rge_gone(sc));
}

/* how often to look whether an access has ended, once a microsecond; and what came of it */
static int
rge_tries(struct rge_softc *sc)
{
	return (rge_dead(sc) || !anaInTime(&sc->sc_card) ? 1 : 20000);
}

static void
rge_waited(struct rge_softc *sc, int i)
{
	if (i >= 20000)
		sc->sc_waitfails++;
}

void
rge_write_csi(struct rge_softc *sc, uint32_t reg, uint32_t val)
{
	int i;

	RGE_WRITE_4(sc, RGE_CSIDR, val);
	RGE_WRITE_4(sc, RGE_CSIAR, (reg & RGE_CSIAR_ADDR_MASK) |
	    (RGE_CSIAR_BYTE_EN << RGE_CSIAR_BYTE_EN_SHIFT) | RGE_CSIAR_BUSY);

	for (i = 0; i < rge_tries(sc); i++) {
		 DELAY(1);
		 if (!(RGE_READ_4(sc, RGE_CSIAR) & RGE_CSIAR_BUSY))
			break;
	}
	rge_waited(sc, i);

	DELAY(20);
}

uint32_t
rge_read_csi(struct rge_softc *sc, uint32_t reg)
{
	int i;

	RGE_WRITE_4(sc, RGE_CSIAR, (reg & RGE_CSIAR_ADDR_MASK) |
	    (RGE_CSIAR_BYTE_EN << RGE_CSIAR_BYTE_EN_SHIFT));

	for (i = 0; i < rge_tries(sc); i++) {
		 DELAY(1);
		 if (RGE_READ_4(sc, RGE_CSIAR) & RGE_CSIAR_BUSY)
			break;
	}
	rge_waited(sc, i);

	DELAY(20);

	return (RGE_READ_4(sc, RGE_CSIDR));
}

void
rge_write_mac_ocp(struct rge_softc *sc, uint16_t reg, uint16_t val)
{
	uint32_t tmp;

	tmp = (reg >> 1) << RGE_MACOCP_ADDR_SHIFT;
	tmp += val;
	tmp |= RGE_MACOCP_BUSY;
	RGE_WRITE_4(sc, RGE_MACOCP, tmp);
}

uint16_t
rge_read_mac_ocp(struct rge_softc *sc, uint16_t reg)
{
	uint32_t val;

	val = (reg >> 1) << RGE_MACOCP_ADDR_SHIFT;
	RGE_WRITE_4(sc, RGE_MACOCP, val);

	return (RGE_READ_4(sc, RGE_MACOCP) & RGE_MACOCP_DATA_MASK);
}

void
rge_write_ephy(struct rge_softc *sc, uint16_t reg, uint16_t val)
{
	uint32_t tmp;
	int i;

	tmp = (reg & RGE_EPHYAR_ADDR_MASK) << RGE_EPHYAR_ADDR_SHIFT;
	tmp |= RGE_EPHYAR_BUSY | (val & RGE_EPHYAR_DATA_MASK);
	RGE_WRITE_4(sc, RGE_EPHYAR, tmp);

	for (i = 0; i < rge_tries(sc); i++) {
		DELAY(1);
		if (!(RGE_READ_4(sc, RGE_EPHYAR) & RGE_EPHYAR_BUSY))
			break;
	}
	rge_waited(sc, i);

	DELAY(20);
}

uint16_t
rge_read_ephy(struct rge_softc *sc, uint16_t reg)
{
	uint32_t val;
	int i;

	val = (reg & RGE_EPHYAR_ADDR_MASK) << RGE_EPHYAR_ADDR_SHIFT;
	RGE_WRITE_4(sc, RGE_EPHYAR, val);

	for (i = 0; i < rge_tries(sc); i++) {
		DELAY(1);
		val = RGE_READ_4(sc, RGE_EPHYAR);
		if (val & RGE_EPHYAR_BUSY)
			break;
	}
	rge_waited(sc, i);

	DELAY(20);

	return (val & RGE_EPHYAR_DATA_MASK);
}

void
rge_write_phy(struct rge_softc *sc, uint16_t addr, uint16_t reg, uint16_t val)
{
	uint16_t off, phyaddr;

	phyaddr = addr ? addr : RGE_PHYBASE + (reg / 8);
	phyaddr <<= 4;

	off = addr ? reg : 0x10 + (reg % 8);

	phyaddr += (off - 16) << 1;

	rge_write_phy_ocp(sc, phyaddr, val);
}

uint16_t
rge_read_phy(struct rge_softc *sc, uint16_t addr, uint16_t reg)
{
	uint16_t off, phyaddr;

	phyaddr = addr ? addr : RGE_PHYBASE + (reg / 8);
	phyaddr <<= 4;

	off = addr ? reg : 0x10 + (reg % 8);

	phyaddr += (off - 16) << 1;

	return (rge_read_phy_ocp(sc, phyaddr));
}

void
rge_write_phy_ocp(struct rge_softc *sc, uint16_t reg, uint16_t val)
{
	uint32_t tmp;
	int i;

	/* time is up: thousands of patch words would follow, and the version that calls them complete */
	if (rge_dead(sc) || !anaInTime(&sc->sc_card))
		return;

	tmp = (reg >> 1) << RGE_PHYOCP_ADDR_SHIFT;
	tmp |= RGE_PHYOCP_BUSY | val;
	RGE_WRITE_4(sc, RGE_PHYOCP, tmp);

	for (i = 0; i < rge_tries(sc); i++) {
		DELAY(1);
		if (!(RGE_READ_4(sc, RGE_PHYOCP) & RGE_PHYOCP_BUSY))
			break;
	}
	rge_waited(sc, i);
}

uint16_t
rge_read_phy_ocp(struct rge_softc *sc, uint16_t reg)
{
	uint32_t val;
	int i;

	val = (reg >> 1) << RGE_PHYOCP_ADDR_SHIFT;
	RGE_WRITE_4(sc, RGE_PHYOCP, val);

	for (i = 0; i < rge_tries(sc); i++) {
		DELAY(1);
		val = RGE_READ_4(sc, RGE_PHYOCP);
		if (val & RGE_PHYOCP_BUSY)
			break;
	}
	rge_waited(sc, i);

	return (val & RGE_PHYOCP_DATA_MASK);
}

int
rge_get_link_status(struct rge_softc *sc)
{
	uint16_t status = RGE_READ_2(sc, RGE_PHYSTAT);

	return (status != 0xffff && (status & RGE_PHYSTAT_LINK) ? 1 : 0);
}

/* the card no longer answers: every register reads as ones; or it answers for no chip we know (all zeros, after a loss of
 * power or behind a sick bridge): changing single bits of such registers would write the nonsense back. Read twice, so that
 * one bad read does not stop a card that works. */
int
rge_gone(struct rge_softc *sc)
{
	uint32_t v = 0;
	int i;

	for (i = 0; i < 2; i++) {
		v = RGE_READ_4(sc, RGE_TXCFG);
		if (v != 0xffffffff && (!sc->rge_hwrev ||
		    (v & RGE_TXCFG_HWREV) == sc->rge_hwrev))
			return (0);
	}
	return (1);
}

/* ---- if_rge.c, the parts that meet the OS: adapted to fixed buffers and the IOKit side ---- */

static int
rge_fls(uint32_t v)
{
	int n = 0;

	while (v) {
		n++;
		v >>= 1;
	}
	return (n);
}

/* OpenBSD's ether_crc32_be */
static uint32_t
rge_crc32_be(const uint8_t *buf, size_t len)
{
	uint32_t c = 0xffffffff, carry;
	size_t i;
	int bit;
	uint8_t data;

	for (i = 0; i < len; i++) {
		for (data = buf[i], bit = 0; bit < 8; bit++, data >>= 1) {
			carry = ((c & 0x80000000) ? 1 : 0) ^ (data & 0x01);
			c <<= 1;
			if (carry)
				c = (c ^ 0x04c11db6) | carry;
		}
	}
	return (c);
}

/* Whether rge_attach knows this TxConfig revision (its own switch, for the IOKit side's probe). */
int
rge_known(uint32_t hwrev)
{
	switch (hwrev) {
	case 0x60900000:	/* RTL8125 (A) */
	case 0x64100000:	/* RTL8125B */
	case 0x68100000:	/* RTL8125BP */
	case 0x68800000:	/* RTL8125D */
	case 0x68900000:	/* RTL8125D */
	case 0x64900000:	/* RTL8126 */
	case 0x64a00000:	/* RTL8126 */
		return (1);
	}
	return (0);
}

/*
 * Put the card into D0 before its registers are read. Firmware, or Windows with fast startup, can leave it in D3, where
 * every register reads as ones and the revision would look unknown. Leaving D3 may reset the configuration header
 * (No_Soft_Reset clear), so that is saved and put back. pm: the power management capability. Returns whether it slept.
 */
int
rge_power_up(uint32_t (*rd)(void *, int), void (*wr)(void *, int, uint32_t), void *ctx, int pm)
{
	uint32_t csr, head[16];
	int i;

	if (!pm || ((csr = rd(ctx, pm + 4)) & 3) == 0 || csr == 0xffffffff)
		return (0);
	for (i = 1; i < 16; i++)
		head[i] = rd(ctx, i * 4);
	wr(ctx, pm + 4, csr & 0x00001e00);	/* D0; PME_En and the write-1-to-clear PME status stay out of it */
	IOSleep(10);
	for (i = 15; i > 1; i--)
		if (i != 2 && rd(ctx, i * 4) != head[i])
			wr(ctx, i * 4, head[i]);
	wr(ctx, 4, head[1] & 0xffff);		/* the command last, once the BARs are back; the status half stays */
	return (1);
}

/*
 * Called by the timer: the chip has unmasked work pending, the filter did not mask it, and no interrupt was handled
 * since the last check. One such check can be an interrupt on its way; RGE_LOSTINTR_MAX in a row are not. When only some
 * get lost, the next frame's interrupt ends the row, but every loss holds the card up for a second or two: lossy
 * counts those too, forgets one in RGE_LOSTINTR_COST good checks, and stays once it has reached RGE_LOSTINTR_LOSSY.
 */
int
rge_lost_intr(struct rge_softc *sc, struct rge_lostintr *l)
{
	uint32_t mask = RGE_READ_4(sc, RGE_IMR), status = RGE_READ_4(sc, RGE_ISR);
	int quiet = l->seen == l->last;

	l->last = l->seen;
	if (!quiet)
		l->missed = 0;
	if (!quiet || status == 0xffffffff || !(status & mask)) {
		if (l->lossy > 0 && l->lossy < RGE_LOSTINTR_LOSSY)
			l->lossy--;
		return (0);
	}
	if (l->missed < RGE_LOSTINTR_MAX)
		l->missed++;
	if (l->lossy < RGE_LOSTINTR_LOSSY)
		l->lossy += RGE_LOSTINTR_COST;
	if (l->lossy > RGE_LOSTINTR_LOSSY)
		l->lossy = RGE_LOSTINTR_LOSSY;
	return (1);
}

/* Load the addresses of the RX and TX lists into the chip. */
static void
rge_load_rings(struct rge_softc *sc)
{
	RGE_WRITE_4(sc, RGE_RXDESC_ADDR_LO, (uint32_t)sc->rge_rx_list_pa);
	RGE_WRITE_4(sc, RGE_RXDESC_ADDR_HI, (uint32_t)(sc->rge_rx_list_pa >> 32));
	RGE_WRITE_4(sc, RGE_TXDESC_ADDR_LO, (uint32_t)sc->rge_tx_list_pa);
	RGE_WRITE_4(sc, RGE_TXDESC_ADDR_HI, (uint32_t)(sc->rge_tx_list_pa >> 32));
}

/*
 * rge_attach: the revision probe and what the attach hook does before the interface exists. The firmware the
 * hook loads from disk comes from rge_fw.h instead; 8127 revisions are refused (AnathemaRGE matches 10ec:8125,
 * 10ec:8126 and 10ec:3000, the Killer E3000: an RTL8125 under another id, as in OpenBSD's rge_devices).
 */
int
rge_attach(struct rge_softc *sc)
{
	uint32_t hwrev;
	uint8_t eaddr[ETHER_ADDR_LEN];

	if (!rge_begin(sc, 3000))
		return (ENXIO);
	/* Determine hardware revision */
	hwrev = RGE_READ_4(sc, RGE_TXCFG) & RGE_TXCFG_HWREV;
	sc->rge_hwrev = hwrev;
	sc->rge_rcodefound = -1;
	switch (hwrev) {
	case 0x60900000:
		sc->rge_type = MAC_R25;
		sc->rge_chipname = "RTL8125";
		sc->rge_macp = rtl8125_mac_bps;
		sc->rge_nmac = nitems(rtl8125_mac_bps);
		sc->rge_phyp = mac_r25_mcu;
		sc->rge_nphy = nitems(mac_r25_mcu);
		break;
	case 0x64100000:
		sc->rge_type = MAC_R25B;
		sc->rge_chipname = "RTL8125B";
		sc->rge_macp = rtl8125b_mac_bps;
		sc->rge_nmac = nitems(rtl8125b_mac_bps);
		sc->rge_phyp = mac_r25b_mcu;
		sc->rge_nphy = nitems(mac_r25b_mcu);
		break;
	case 0x64900000:
		sc->rge_type = MAC_R26_1;
		sc->rge_chipname = "RTL8126";
		sc->rge_macp = rtl8126_1_mac_bps;
		sc->rge_nmac = nitems(rtl8126_1_mac_bps);
		sc->rge_phyp = mac_r26_1_mcu;
		sc->rge_nphy = nitems(mac_r26_1_mcu);
		sc->rge_flags |= RGE_FLAG_RXDESCV2 | RGE_FLAG_TXDESCV2;
		break;
	case 0x64a00000:
		sc->rge_type = MAC_R26_2;
		sc->rge_chipname = "RTL8126";
		sc->rge_macp = rtl8126_2_mac_bps;
		sc->rge_nmac = nitems(rtl8126_2_mac_bps);
		sc->rge_phyp = mac_r26_2_mcu;
		sc->rge_nphy = nitems(mac_r26_2_mcu);
		sc->rge_flags |= RGE_FLAG_RXDESCV2 | RGE_FLAG_TXDESCV2;
		break;
	case 0x68100000:
		/* no PHY microcode for this one: rge_phy_config_mac_r25bp loads none */
		sc->rge_type = MAC_R25BP;
		sc->rge_chipname = "RTL8125BP";
		sc->rge_macp = rtl8125bp_mac_bps;
		sc->rge_nmac = nitems(rtl8125bp_mac_bps);
		sc->rge_phyp = NULL;
		sc->rge_nphy = 0;
		sc->rge_flags |= RGE_FLAG_RXDESCV2;
		break;
	case 0x68800000:
		sc->rge_type = MAC_R25D_1;
		sc->rge_chipname = "RTL8125D";
		sc->rge_macp = rtl8125d_1_mac_bps;
		sc->rge_nmac = nitems(rtl8125d_1_mac_bps);
		sc->rge_phyp = mac_r25d_1_mcu;
		sc->rge_nphy = nitems(mac_r25d_1_mcu);
		sc->rge_flags |= RGE_FLAG_RXDESCV2;
		break;
	case 0x68900000:
		sc->rge_type = MAC_R25D_2;
		sc->rge_chipname = "RTL8125D";
		sc->rge_macp = rtl8125d_2_mac_bps;
		sc->rge_nmac = nitems(rtl8125d_2_mac_bps);
		sc->rge_phyp = mac_r25d_2_mcu;
		sc->rge_nphy = nitems(mac_r25d_2_mcu);
		sc->rge_flags |= RGE_FLAG_RXDESCV2;
		break;
	default:
		printf("%s: unknown version 0x%08x\n", sc->sc_dev.dv_xname, hwrev);
		return (ENXIO);
	}

	/* PCI Express: disable ASPM L0s/L1 and clock PM (link control at capability + 0x10). */
	if (sc->sc_pcie_off) {
		uint32_t reg = sc->sc_cfg_read32(sc->sc_cfg_ctx, sc->sc_pcie_off + 0x10);
		reg &= ~(0x0001 | 0x0002 | 0x0100);
		sc->sc_cfg_write32(sc->sc_cfg_ctx, sc->sc_pcie_off + 0x10, reg);
	}

	rge_get_macaddr(sc, eaddr);
	memcpy(sc->sc_enaddr, eaddr, ETHER_ADDR_LEN);

	/* rge_attachhook: chip init once, so the PHY and MAC microcode are in before the first ifconfig up */
	if (rge_chipinit(sc))
		return (ETIMEDOUT);

	/* The reset left the last owner's ring addresses in: ours (empty) instead, before macOS lets the chip transfer. */
	RGE_SETBIT_1(sc, RGE_EECMD, RGE_EECMD_WRITECFG);
	rge_load_rings(sc);
	RGE_CLRBIT_1(sc, RGE_EECMD, RGE_EECMD_WRITECFG);
	sc->sc_media = RGE_MEDIA_AUTO;
	return (0);
}

static void
rge_rx_list_init(struct rge_softc *sc)
{
	int i;

	memset(sc->rge_rx_list, 0, RGE_RX_CNT * sizeof(struct rge_rx_desc));
	/* rge_newbuf for every slot: the buffer, its length, OWN; EOR on the last */
	for (i = 0; i < RGE_RX_CNT; i++) {
		struct rge_rx_desc *r = &sc->rge_rx_list[i];
		struct rge_rx_desc_v2 *rv2 = &((struct rge_rx_desc_v2 *)sc->rge_rx_list)[i];
		uint32_t cmdsts = RGE_BUF_SIZE;

		if (i == RGE_RX_CNT - 1)
			cmdsts |= RGE_RDCMDSTS_EOR;
		if (sc->rge_flags & RGE_FLAG_RXDESCV2) {
			rv2->rx_qword0.rge_extsts = 0;
			rv2->qword0.rge_addr = htole64(rge_rx_slot_pa(sc, i));
			__asm__ volatile("" ::: "memory");
			rv2->rx_qword0.rge_cmdsts = htole32(cmdsts | RGE_RDCMDSTS_OWN);
			continue;
		}
		r->hi_qword1.rx_qword4.rge_extsts = 0;
		r->hi_qword0.rge_addr = htole64(rge_rx_slot_pa(sc, i));
		__asm__ volatile("" ::: "memory");
		r->hi_qword1.rx_qword4.rge_cmdsts = htole32(cmdsts | RGE_RDCMDSTS_OWN);
	}
	sc->rge_rxq_considx = 0;
	sc->rge_rx_frag = 0;
}

static void
rge_tx_list_init(struct rge_softc *sc)
{
	memset(sc->rge_tx_list, 0, RGE_TX_CNT * sizeof(struct rge_tx_desc));
	if (sc->rge_flags & RGE_FLAG_RXDESCV2)
		((struct rge_tx_desc_v2 *)sc->rge_tx_list)[RGE_TX_CNT - 1].rge_cmdsts =
		    htole32(RGE_TDCMDSTS_EOR);
	else
		sc->rge_tx_list[RGE_TX_CNT - 1].rge_cmdsts = htole32(RGE_TDCMDSTS_EOR);
	sc->rge_txq_prodidx = sc->rge_txq_considx = 0;
}

int
rge_init(struct rge_softc *sc)
{
	uint32_t rxconf, val;
	int i, num_miti;

	sc->sc_waitfails = 0;
	rge_stop(sc);
	if (!rge_begin(sc, 3000))
		return (ENXIO);

	/* Set MAC address. */
	rge_set_macaddr(sc, sc->sc_enaddr);

	/* Initialize RX and TX descriptors lists. */
	rge_rx_list_init(sc);
	rge_tx_list_init(sc);

	if (rge_chipinit(sc))
		return (ETIMEDOUT);

	if (rge_phy_config(sc) || rge_dead(sc) || !anaInTime(&sc->sc_card))
		return (ETIMEDOUT);

	/* what the PHY says its microcode is now: a load that did not take shows here */
	rge_write_phy_ocp(sc, 0xa436, 0x801e);
	sc->rge_rcodenow = rge_read_phy_ocp(sc, 0xa438);

	RGE_SETBIT_1(sc, RGE_EECMD, RGE_EECMD_WRITECFG);

	RGE_CLRBIT_1(sc, 0xf1, 0x80);
	rge_disable_aspm_clkreq(sc);
	RGE_WRITE_2(sc, RGE_EEE_TXIDLE_TIMER,
	    RGE_JUMBO_MTU + ETHER_HDR_LEN + 32);

	rge_load_rings(sc);
	/* a card that takes no writes still has other addresses: it must not transfer */
	if (RGE_READ_4(sc, RGE_RXDESC_ADDR_LO) != (uint32_t)sc->rge_rx_list_pa ||
	    RGE_READ_4(sc, RGE_RXDESC_ADDR_HI) != (uint32_t)(sc->rge_rx_list_pa >> 32) ||
	    RGE_READ_4(sc, RGE_TXDESC_ADDR_LO) != (uint32_t)sc->rge_tx_list_pa ||
	    RGE_READ_4(sc, RGE_TXDESC_ADDR_HI) != (uint32_t)(sc->rge_tx_list_pa >> 32) ||
	    !anaInTime(&sc->sc_card))
		return (ETIMEDOUT);
	if (sc->sc_busmaster)
		sc->sc_busmaster(sc->sc_ctx, 1);

	/* Set the initial RX and TX configurations. */
	if (sc->rge_type == MAC_R25)
		rxconf = RGE_RXCFG_CONFIG;
	else if (sc->rge_type == MAC_R25B)
		rxconf = RGE_RXCFG_CONFIG_8125B;
	else if (sc->rge_type == MAC_R25BP || RGE_TYPE_R25D(sc))
		rxconf = RGE_RXCFG_CONFIG_8125D;
	else
		rxconf = RGE_RXCFG_CONFIG_8126;
	if (sc->rge_flags & RGE_FLAG_RXDESCV2)
		rxconf &= ~RGE_RXCFG_ENBDESCV1;
	RGE_WRITE_4(sc, RGE_RXCFG, rxconf);
	RGE_WRITE_4(sc, RGE_TXCFG, RGE_TXCFG_CONFIG);

	val = rge_read_csi(sc, 0x70c) & ~0x3f000000;
	rge_write_csi(sc, 0x70c, val | 0x27000000);

	if (RGE_TYPE_R26(sc)) {
		/* Disable L1 timeout. */
		val = sc->sc_cfg_read32(sc->sc_cfg_ctx, 0x890) & ~0x00000001;
		sc->sc_cfg_write32(sc->sc_cfg_ctx, 0x890, val);
	} else if (!(sc->rge_type == MAC_R25BP || RGE_TYPE_R25D(sc)))
		RGE_WRITE_2(sc, 0x0382, 0x221b);

	RGE_WRITE_4(sc, RGE_RSS_CTRL, 0);

	val = RGE_READ_2(sc, RGE_RXQUEUE_CTRL) & ~0x001c;
	RGE_WRITE_2(sc, RGE_RXQUEUE_CTRL, val | (rge_fls(1) - 1) << 2);

	RGE_CLRBIT_1(sc, RGE_CFG1, RGE_CFG1_SPEED_DOWN);

	rge_write_mac_ocp(sc, 0xc140, 0xffff);
	rge_write_mac_ocp(sc, 0xc142, 0xffff);

	if (sc->rge_flags & RGE_FLAG_TXDESCV2) {
		val = rge_read_mac_ocp(sc, 0xeb58) & ~0x0003;
		rge_write_mac_ocp(sc, 0xeb58, val | 0x0002);
	} else
		RGE_MAC_SETBIT(sc, 0xeb58, 0x0001);

	if (sc->rge_flags & RGE_FLAG_RXDESCV2)
		RGE_SETBIT_1(sc, RGE_RXDESC_TYPE_CTRL, 0x02);

	if (sc->rge_type == MAC_R25BP || RGE_TYPE_R25D(sc) || RGE_TYPE_R26(sc))
		RGE_CLRBIT_1(sc, RGE_RXDESC_TYPE_CTRL,
		    RGE_RXDESC_TYPE_CTRL_DROP_CRC_EN);

	val = rge_read_mac_ocp(sc, 0xe614) & ~0x0700;
	if (sc->rge_type == MAC_R25B)
		rge_write_mac_ocp(sc, 0xe614, val | 0x0200);
	else
		rge_write_mac_ocp(sc, 0xe614, val | 0x0300);

	val = rge_read_mac_ocp(sc, 0xe63e) & ~0x0c00;
	rge_write_mac_ocp(sc, 0xe63e, val | ((rge_fls(1) - 1) & 0x03) << 10);

	val = rge_read_mac_ocp(sc, 0xe63e) & ~0x0030;
	rge_write_mac_ocp(sc, 0xe63e, val | 0x0020);

	RGE_MAC_CLRBIT(sc, 0xc0b4, 0x0001);
	RGE_MAC_SETBIT(sc, 0xc0b4, 0x0001);

	RGE_MAC_SETBIT(sc, 0xc0b4, 0x000c);

	val = rge_read_mac_ocp(sc, 0xeb6a) & ~0x00ff;
	rge_write_mac_ocp(sc, 0xeb6a, val | 0x0033);

	val = rge_read_mac_ocp(sc, 0xeb50) & ~0x03e0;
	rge_write_mac_ocp(sc, 0xeb50, val | 0x0040);

	RGE_MAC_CLRBIT(sc, 0xe056, 0x00f0);

	RGE_WRITE_1(sc, RGE_TDFNR, 0x10);

	RGE_MAC_CLRBIT(sc, 0xe040, 0x1000);

	val = rge_read_mac_ocp(sc, 0xea1c) & ~0x0003;
	rge_write_mac_ocp(sc, 0xea1c, val | 0x0001);

	if (sc->rge_type == MAC_R25 || sc->rge_type == MAC_R25B ||
	    sc->rge_type == MAC_R25BP)
		rge_write_mac_ocp(sc, 0xe0c0, 0x4400);
	else if (RGE_TYPE_R25D(sc))
		rge_write_mac_ocp(sc, 0xe0c0, 0x4403);
	else
		rge_write_mac_ocp(sc, 0xe0c0, 0x4000);

	RGE_MAC_SETBIT(sc, 0xe052, 0x0060);
	RGE_MAC_CLRBIT(sc, 0xe052, 0x0088);

	val = rge_read_mac_ocp(sc, 0xd430) & ~0x0fff;
	rge_write_mac_ocp(sc, 0xd430, val | 0x045f);

	RGE_SETBIT_1(sc, RGE_DLLPR, RGE_DLLPR_PFM_EN | RGE_DLLPR_TX_10M_PS_EN);
	RGE_SETBIT_1(sc, RGE_PPSW, 0x40);

	if (sc->rge_type == MAC_R25)
		RGE_SETBIT_1(sc, RGE_MCUCMD, 0x01);

	/* Disable EEE plus. */
	RGE_MAC_CLRBIT(sc, 0xe080, 0x0002);

	if (RGE_TYPE_R26(sc))
		RGE_MAC_CLRBIT(sc, 0xea1c, 0x0304);
	else
		RGE_MAC_CLRBIT(sc, 0xea1c, 0x0004);

	/* Clear tcam entries. */
	RGE_MAC_SETBIT(sc, 0xeb54, 0x0001);
	DELAY(1);
	RGE_MAC_CLRBIT(sc, 0xeb54, 0x0001);

	RGE_CLRBIT_2(sc, 0x1880, 0x0030);

	/*
	 * Config interrupt type. OpenBSD leaves the first RTL8125 out, but one that comes up with one interrupt per
	 * MSI-X vector still on would never signal the vector this driver listens to.
	 */
	val = RGE_READ_1(sc, RGE_INT_CFG0);
	val &= ~RGE_INT_CFG0_EN;
	if (sc->rge_type == MAC_R25BP || RGE_TYPE_R25D(sc))
		val &= ~RGE_INT_CFG0_AUTO_CLEAR_IMR;
	RGE_WRITE_1(sc, RGE_INT_CFG0, val);

	/* Clear timer interrupts. */
	RGE_WRITE_4(sc, RGE_TIMERINT0, 0);
	RGE_WRITE_4(sc, RGE_TIMERINT1, 0);
	RGE_WRITE_4(sc, RGE_TIMERINT2, 0);
	RGE_WRITE_4(sc, RGE_TIMERINT3, 0);

	num_miti = (sc->rge_type == MAC_R25B || RGE_TYPE_R26(sc)) ? 32 : 64;
	/* Clear interrupt moderation timer. */
	for (i = 0; i < num_miti; i++)
		RGE_WRITE_4(sc, RGE_INTMITI(i), 0);

	if (sc->rge_type == MAC_R25B || RGE_TYPE_R26(sc)) {
		val = RGE_INT_CFG0_TIMEOUT_BYPASS |
		    RGE_INT_CFG0_MITIGATION_BYPASS;
		if (RGE_TYPE_R26(sc))
			val |= RGE_INT_CFG0_RDU_BYPASS_8126;
		RGE_CLRBIT_1(sc, RGE_INT_CFG0, val);
		RGE_WRITE_2(sc, RGE_INT_CFG1, 0);
	}

	RGE_MAC_SETBIT(sc, 0xc0ac, 0x1f80);

	rge_write_mac_ocp(sc, 0xe098, 0xc302);

	RGE_MAC_CLRBIT(sc, 0xe032, 0x0003);
	val = rge_read_csi(sc, 0x98) & ~0x0000ff00;
	rge_write_csi(sc, 0x98, val);
	DELAY(20);

	RGE_MAC_CLRBIT(sc, 0xe092, 0x00ff);

	if (RGE_TYPE_R25D(sc)) {
		RGE_MAC_CLRBIT(sc, 0xd3f0, 0x0001);
		RGE_MAC_CLRBIT(sc, 0xd3f2, 0x0001);
		RGE_MAC_CLRBIT(sc, 0xe85a, 0x0040);
	}

	/* no hardware VLAN tagging here: the RXCFG_VLANSTRIP bits stay clear */

	RGE_SETBIT_2(sc, RGE_CPLUSCMD, RGE_CPLUSCMD_RXCSUM);
	RGE_READ_2(sc, RGE_CPLUSCMD);

	/* Set Maximum frame size. */
	if (sc->rge_type == MAC_R25 || sc->rge_type == MAC_R25B)
		RGE_WRITE_2(sc, RGE_RXMAXSIZE, RGE_JUMBO_FRAMELEN);
	else
		RGE_WRITE_2(sc, RGE_RXMAXSIZE,
		    RGE_JUMBO_FRAMELEN | RGE_RXCFG_VLANPHYS);

	/* Disable RXDV gate. */
	RGE_CLRBIT_1(sc, RGE_PPSW, 0x08);

	/* Program promiscuous mode and multicast filters. */
	sc->sc_running = 1;
	rge_iff(sc);

	rge_disable_aspm_clkreq(sc);

	RGE_CLRBIT_1(sc, RGE_EECMD, RGE_EECMD_WRITECFG);
	DELAY(10);

	rge_ifmedia_upd(sc);

	/* Enable transmit and receive. */
	RGE_WRITE_1(sc, RGE_CMD, RGE_CMD_TXENB | RGE_CMD_RXENB);

	/* Enable interrupts. */
	rge_setup_intr(sc, RGE_IMTYPE_SIM);

	sc->sc_link = 0;
	return (0);
}

/*
 * Stop the adapter. OpenBSD also frees the RX and TX mbufs here; the fixed buffers stay, rge_init refills the
 * descriptors.
 */
void
rge_stop(struct rge_softc *sc)
{
	rge_begin(sc, 500);
	sc->sc_timer = 0;
	sc->sc_running = 0;
	sc->rge_timerintr = 0;

	RGE_CLRBIT_4(sc, RGE_RXCFG, RGE_RXCFG_ALLPHYS | RGE_RXCFG_INDIV |
	    RGE_RXCFG_MULTI | RGE_RXCFG_BROAD | RGE_RXCFG_RUNT |
	    RGE_RXCFG_ERRPKT);

	rge_hw_reset(sc);

	RGE_MAC_CLRBIT(sc, 0xc0ac, 0x1f80);
	if (sc->sc_busmaster)
		sc->sc_busmaster(sc->sc_ctx, 0);
}

/* Set media options (rge_ifmedia_upd, with the medium from sc_media instead of ifmedia). */
int
rge_ifmedia_upd(struct rge_softc *sc)
{
	int anar, gig, val;

	/* Disable Gigabit Lite. */
	RGE_PHY_CLRBIT(sc, 0xa428, 0x0200);
	if (RGE_TYPE_R26(sc))
		RGE_PHY_CLRBIT(sc, 0xa5ea, 0x0007);
	else
		RGE_PHY_CLRBIT(sc, 0xa5ea, 0x0001);

	val = rge_read_phy_ocp(sc, 0xa5d4) & ~RGE_ADV_2500TFDX;
	if (RGE_TYPE_R26(sc))
		val &= ~RGE_ADV_5000TFDX;

	anar = ANAR_TX_FD | ANAR_TX | ANAR_10_FD | ANAR_10;
	gig = GTCR_ADV_1000TFDX | GTCR_ADV_1000THDX;

	switch (sc->sc_media) {
	case RGE_MEDIA_AUTO:
		val |= RGE_ADV_2500TFDX;
		if (RGE_TYPE_R26(sc))
			val |= RGE_ADV_5000TFDX;
		break;
	case RGE_MEDIA_5000:
		val |= RGE_ADV_5000TFDX;
		break;
	case RGE_MEDIA_2500:
		val |= RGE_ADV_2500TFDX;
		break;
	case RGE_MEDIA_1000:
		break;
	case RGE_MEDIA_100:
		gig = rge_read_phy(sc, 0, MII_100T2CR) &
		    ~(GTCR_ADV_1000TFDX | GTCR_ADV_1000THDX);
		anar = sc->sc_media_fdx ?
		    ANAR_TX | ANAR_TX_FD | ANAR_10_FD | ANAR_10 :
		    ANAR_TX | ANAR_10_FD | ANAR_10;
		break;
	case RGE_MEDIA_10:
		gig = rge_read_phy(sc, 0, MII_100T2CR) &
		    ~(GTCR_ADV_1000TFDX | GTCR_ADV_1000THDX);
		anar = sc->sc_media_fdx ? ANAR_10_FD | ANAR_10 : ANAR_10;
		break;
	}

	rge_write_phy(sc, 0, MII_ANAR, anar | ANAR_PAUSE_ASYM | ANAR_FC);
	rge_write_phy(sc, 0, MII_100T2CR, gig);
	rge_write_phy_ocp(sc, 0xa5d4, val);
	rge_write_phy(sc, 0, MII_BMCR, BMCR_RESET | BMCR_AUTOEN |
	    BMCR_STARTNEG);

	return (0);
}

/* What rge_ifmedia_sts reports, as a speed in Mbit/s (0: no link). */
int
rge_link_speed(struct rge_softc *sc, int *fdx)
{
	uint16_t status;

	if (!rge_get_link_status(sc))
		return (0);
	status = RGE_READ_2(sc, RGE_PHYSTAT);
	*fdx = (status & RGE_PHYSTAT_FDX) ||
	    (status & (RGE_PHYSTAT_1000MBPS | RGE_PHYSTAT_2500MBPS |
	    RGE_PHYSTAT_5000MBPS));
	if (status & RGE_PHYSTAT_10MBPS)
		return (10);
	if (status & RGE_PHYSTAT_100MBPS)
		return (100);
	if (status & RGE_PHYSTAT_1000MBPS)
		return (1000);
	if (status & RGE_PHYSTAT_2500MBPS)
		return (2500);
	if (status & RGE_PHYSTAT_5000MBPS)
		return (5000);
	return (0);
}

void
rge_iff(struct rge_softc *sc)
{
	uint32_t hashes[2];
	uint32_t rxfilt;
	uint32_t i;
	int h = 0;

	rxfilt = RGE_READ_4(sc, RGE_RXCFG);
	rxfilt &= ~(RGE_RXCFG_ALLPHYS | RGE_RXCFG_MULTI);

	/*
	 * Always accept frames destined to our station address.
	 * Always accept broadcast frames.
	 */
	rxfilt |= RGE_RXCFG_INDIV | RGE_RXCFG_BROAD;

	if (sc->sc_promisc || sc->sc_allmulti) {
		rxfilt |= RGE_RXCFG_MULTI;
		if (sc->sc_promisc)
			rxfilt |= RGE_RXCFG_ALLPHYS;
		hashes[0] = hashes[1] = 0xffffffff;
	} else {
		rxfilt |= RGE_RXCFG_MULTI;
		/* Program new filter. */
		memset(hashes, 0, sizeof(hashes));

		for (i = 0; i < sc->sc_mcast_cnt; i++) {
			h = rge_crc32_be(sc->sc_mcast[i],
			    ETHER_ADDR_LEN) >> 26;

			if (h < 32)
				hashes[0] |= (1 << h);
			else
				hashes[1] |= (1 << (h - 32));
		}
	}

	RGE_WRITE_4(sc, RGE_RXCFG, rxfilt);
	RGE_WRITE_4(sc, RGE_MAR0, swap32(hashes[1]));
	RGE_WRITE_4(sc, RGE_MAR4, swap32(hashes[0]));
}

int
rge_rxstatus_mask(struct rge_softc *sc, int status)
{
	switch (status) {
	case CMDSTS_EOF:
		return (sc->rge_flags & RGE_FLAG_RXDESCV2) ?
		    RGE_RDCMDSTS_EOF_V2 : RGE_RDCMDSTS_EOF;
	case CMDSTS_SOF:
		return (sc->rge_flags & RGE_FLAG_RXDESCV2) ?
		    RGE_RDCMDSTS_SOF_V2 : RGE_RDCMDSTS_SOF;
	default:
		return (sc->rge_flags & RGE_FLAG_RXDESCV2) ?
		    RGE_RDCMDSTS_RXERRSUM_V2 : RGE_RDCMDSTS_RXERRSUM;
	}
}

/* rge_rxcsum, as flags for the IOKit side */
static int
rge_rxcsum(struct rge_softc *sc, uint32_t cmdsts, uint32_t extsts)
{
	int csum = 0;

	if (sc->rge_flags & RGE_FLAG_RXDESCV2) {
		if (extsts & RGE_RDEXTSTS_IPV4) {
			csum |= RGE_RXCSUM_IP4;
			if (!(cmdsts & RGE_RDCMDSTS_IPCSUMERR_V2))
				csum |= RGE_RXCSUM_IP4_OK;
		}
		if (extsts & RGE_RDEXTSTS_IPV6)
			csum |= RGE_RXCSUM_IP6;
		if (extsts & (RGE_RDEXTSTS_IPV4 | RGE_RDEXTSTS_IPV6)) {
			if (cmdsts & RGE_RDCMDSTS_TCPPKT_V2) {
				csum |= RGE_RXCSUM_L4 | RGE_RXCSUM_TCP;
				if (!(cmdsts & RGE_RDCMDSTS_TCPCSUMERR_V2))
					csum |= RGE_RXCSUM_L4_OK;
			} else if (cmdsts & RGE_RDCMDSTS_UDPPKT_V2) {
				csum |= RGE_RXCSUM_L4 | RGE_RXCSUM_UDP;
				if (!(cmdsts & RGE_RDCMDSTS_UDPCSUMERR_V2))
					csum |= RGE_RXCSUM_L4_OK;
			}
		}
		return (csum);
	}

	if (extsts & RGE_RDEXTSTS_IPV4) {
		csum |= RGE_RXCSUM_IP4;
		if (!(extsts & RGE_RDEXTSTS_IPCSUMERR))
			csum |= RGE_RXCSUM_IP4_OK;
	}
	if (extsts & RGE_RDEXTSTS_IPV6)
		csum |= RGE_RXCSUM_IP6;
	if (extsts & (RGE_RDEXTSTS_IPV4 | RGE_RDEXTSTS_IPV6)) {
		if (extsts & RGE_RDEXTSTS_TCPPKT) {
			csum |= RGE_RXCSUM_L4 | RGE_RXCSUM_TCP;
			if (!(extsts & RGE_RDEXTSTS_TCPCSUMERR))
				csum |= RGE_RXCSUM_L4_OK;
		} else if (extsts & RGE_RDEXTSTS_UDPPKT) {
			csum |= RGE_RXCSUM_L4 | RGE_RXCSUM_UDP;
			if (!(extsts & RGE_RDEXTSTS_UDPCSUMERR))
				csum |= RGE_RXCSUM_L4_OK;
		}
	}
	return (csum);
}

/*
 * rge_rxeof: frames are copied out of the slot's buffer to the IOKit side and the descriptor goes straight back
 * to the chip. A frame spanning descriptors (larger than a 2 KB buffer: not possible at MTU 1500) is dropped.
 */
/* the status word of one place in the receive ring */
uint32_t
rge_rx_word(struct rge_softc *sc, int i)
{
	return (letoh32((sc->rge_flags & RGE_FLAG_RXDESCV2) ?
	    ((volatile struct rge_rx_desc_v2 *)sc->rge_rx_list)[i].rx_qword0.rge_cmdsts :
	    ((volatile struct rge_rx_desc *)sc->rge_rx_list)[i].hi_qword1.rx_qword4.rge_cmdsts));
}

int
rge_rxeof(struct rge_softc *sc)
{
	int i, rx = 0, n;

	i = sc->rge_rxq_considx;
	for (n = 0; n < RGE_RX_CNT; n++) {
		struct rge_rx_desc *cur_rx = &sc->rge_rx_list[i];
		struct rge_rx_desc_v2 *cur_rx_v2 = &((struct rge_rx_desc_v2 *)sc->rge_rx_list)[i];
		int v2 = sc->rge_flags & RGE_FLAG_RXDESCV2;
		uint32_t rxstat, extsts, cmdsts;
		uint32_t sof = rge_rxstatus_mask(sc, CMDSTS_SOF), eof = rge_rxstatus_mask(sc, CMDSTS_EOF);
		int mlen;

		rxstat = v2 ? letoh32(cur_rx_v2->rx_qword0.rge_cmdsts) :
		    letoh32(cur_rx->hi_qword1.rx_qword4.rge_cmdsts);
		if (rxstat & RGE_RDCMDSTS_OWN)
			break;
		/* OWN first, the rest after it (rge(4): bus_dmamap_sync) */
		__asm__ volatile("" ::: "memory");
		extsts = v2 ? letoh32(cur_rx_v2->rx_qword0.rge_extsts) :
		    letoh32(cur_rx->hi_qword1.rx_qword4.rge_extsts);
		rx = 1;
		mlen = rxstat & RGE_RDCMDSTS_FRAGLEN;

		if (rxstat & rge_rxstatus_mask(sc, CMDSTS_RXERRSUM)) {
			sc->sc_ierror(sc->sc_ctx);
		} else if (!(rxstat & sof) || !(rxstat & eof) || sc->rge_rx_frag) {
			/* part of a frame larger than one buffer */
			if (rxstat & sof)
				sc->sc_ierror(sc->sc_ctx);
			sc->rge_rx_frag = !(rxstat & eof);
		} else if (mlen > ETHER_CRC_LEN) {
			sc->sc_input(sc->sc_ctx, sc->rge_rx_buf + (size_t)i * RGE_BUF_SIZE,
			    mlen - ETHER_CRC_LEN, rge_rxcsum(sc, rxstat, extsts),
			    (extsts & RGE_RDEXTSTS_VTAG) ?
			    (int)swap16(extsts & RGE_RDEXTSTS_VLAN_MASK) : -1);
		}

		/* back to the chip: rge_newbuf without the new mbuf */
		cmdsts = RGE_BUF_SIZE;
		if (i == RGE_RX_CNT - 1)
			cmdsts |= RGE_RDCMDSTS_EOR;
		if (v2) {
			/* the chip writes RSS information over the address: put it back every time */
			cur_rx_v2->rx_qword0.rge_extsts = 0;
			cur_rx_v2->qword0.rge_addr = htole64(rge_rx_slot_pa(sc, i));
			__asm__ volatile("" ::: "memory");
			cur_rx_v2->rx_qword0.rge_cmdsts = htole32(cmdsts | RGE_RDCMDSTS_OWN);
			i = (i + 1) % RGE_RX_CNT;
			continue;
		}
		cur_rx->hi_qword1.rx_qword4.rge_extsts = 0;
		cur_rx->hi_qword0.rge_addr = htole64(rge_rx_slot_pa(sc, i));
		__asm__ volatile("" ::: "memory");
		cur_rx->hi_qword1.rx_qword4.rge_cmdsts = htole32(cmdsts | RGE_RDCMDSTS_OWN);

		i = (i + 1) % RGE_RX_CNT;
	}
	sc->rge_rxq_considx = i;
	return (rx);
}

int
rge_tx_free(struct rge_softc *sc)
{
	int free = sc->rge_txq_considx;

	if (free <= sc->rge_txq_prodidx)
		free += RGE_TX_CNT;
	return (free - sc->rge_txq_prodidx);
}

int
rge_txeof(struct rge_softc *sc)
{
	int cons, prod, idx;
	int free = 0, progress;

	prod = sc->rge_txq_prodidx;
	cons = sc->rge_txq_considx;

	idx = cons;
	while (idx != prod) {
		uint32_t txstat = (sc->rge_flags & RGE_FLAG_TXDESCV2) ?
		    letoh32(((struct rge_tx_desc_v2 *)sc->rge_tx_list)[idx].rge_cmdsts) :
		    letoh32(sc->rge_tx_list[idx].rge_cmdsts);

		if (txstat & RGE_TDCMDSTS_OWN) {
			free = 2;
			break;
		}

		if (txstat & (RGE_TDCMDSTS_EXCESSCOLL | RGE_TDCMDSTS_COLL))
			sc->sc_oerror(sc->sc_ctx, 1);
		if (txstat & RGE_TDCMDSTS_TXERR)
			sc->sc_oerror(sc->sc_ctx, 0);

		idx = (idx + 1) % RGE_TX_CNT;
		free = 1;
	}

	if (free == 0)
		return (0);

	progress = idx != cons;
	sc->rge_txq_considx = idx;
	/*
	 * The watchdog counts from the last frame that left. OpenBSD sets if_timer for every frame it queues, so a chip that
	 * stopped sending was not noticed as long as something was queued every few seconds.
	 */
	if (free == 1)
		sc->sc_timer = 0;
	else {
		if (progress)
			sc->sc_timer = RGE_TX_TIMEOUT;
		rge_txstart(sc);	/* frames left: ring again (rge(4)'s ifq_serialize), a doorbell can get lost while the chip finishes */
	}
	/*
	 * Only when a slot came free: outputPacket looks here too when the ring is full, and a wake-up without room makes the
	 * output queue try again at once, on the work loop, which then never lets go of its gate: with a chip that stood still
	 * the watchdog's timer never ran again.
	 */
	if (progress)
		sc->sc_txdone(sc->sc_ctx);
	return (1);
}

/*
 * rge_encap for a frame the IOKit side copied into the slot's buffer: one descriptor. rge_tx_offload's padding
 * stays: the RTL8125/RTL8125B hang on short UDP frames to port 319/320 with fewer than 47 data bytes, and frames
 * shorter than 60 bytes are padded. Returns the descriptors used.
 */
int
rge_encap(struct rge_softc *sc, int idx, int len)
{
	uint8_t *buf = sc->rge_tx_buf + (size_t)idx * RGE_BUF_SIZE;
	struct rge_tx_desc *d = &sc->rge_tx_list[idx];
	uint32_t cmdsts;
	int padlen = 0;

	if ((sc->rge_type == MAC_R25 || sc->rge_type == MAC_R25B) &&
	    len < 128 + RGE_MIN_PATCHLEN && len >= ETHER_HDR_LEN + 20) {
		int etype = buf[12] << 8 | buf[13], hdrlen = 0, proto = 0;

		if (etype == 0x0800) {
			hdrlen = ETHER_HDR_LEN + (buf[ETHER_HDR_LEN] & 0x0f) * 4;
			proto = buf[ETHER_HDR_LEN + 9];
		} else if (etype == 0x86dd && len >= ETHER_HDR_LEN + 40) {
			hdrlen = ETHER_HDR_LEN + 40;
			proto = buf[ETHER_HDR_LEN + 6];
		}
		if (proto == 17) {
			int udplen = len - hdrlen;

			if (udplen > 3 && udplen < RGE_MIN_PATCHLEN) {
				int port = buf[hdrlen + 2] << 8 | buf[hdrlen + 3];

				if (port == 319 || port == 320)
					padlen = RGE_MIN_PATCHLEN - udplen;
			}
			if (udplen < 8)
				padlen = MAX(padlen, 8 - udplen);
		}
	}
	if (len + padlen < RGE_MIN_FRAMELEN)
		padlen = RGE_MIN_FRAMELEN - len;
	if (padlen > 0) {
		memset(buf + len, 0, padlen);
		len += padlen;
	}

	if (sc->sc_timer == 0)
		sc->sc_timer = RGE_TX_TIMEOUT;

	cmdsts = RGE_TDCMDSTS_SOF | RGE_TDCMDSTS_EOF | len;
	if (idx == RGE_TX_CNT - 1)
		cmdsts |= RGE_TDCMDSTS_EOR;

	if (sc->rge_flags & RGE_FLAG_TXDESCV2) {
		struct rge_tx_desc_v2 *dv2 = &((struct rge_tx_desc_v2 *)sc->rge_tx_list)[idx];

		dv2->rge_extsts = 0;
		dv2->rge_addr = htole64(sc->rge_tx_buf_pa + (uint64_t)idx * RGE_BUF_SIZE);
		__asm__ volatile("" ::: "memory");
		/* Transfer ownership of packet to the chip. */
		dv2->rge_cmdsts = htole32(cmdsts | RGE_TDCMDSTS_OWN);
		return (1);
	}
	d->rge_extsts = 0;
	d->rge_addr = htole64(sc->rge_tx_buf_pa + (uint64_t)idx * RGE_BUF_SIZE);
	__asm__ volatile("" ::: "memory");
	/* Transfer ownership of packet to the chip. */
	d->rge_cmdsts = htole32(cmdsts | RGE_TDCMDSTS_OWN);
	return (1);
}

void
rge_txstart(struct rge_softc *sc)
{
	RGE_WRITE_2(sc, RGE_TXSTART, RGE_TXSTART_START);
}

/* rge_intr, called on the work loop; sc_masked says the filter wrote 0 to IMR already (each access is slow over PCIe, and
 * a trap in a VM) */
int
rge_intr(struct rge_softc *sc)
{
	uint32_t status;
	int claimed = 0, rv;

	if (!sc->sc_running)
		return (0);

	/* Disable interrupts. */
	if (!sc->sc_masked)
		RGE_WRITE_4(sc, RGE_IMR, 0);
	sc->sc_masked = 0;

	if (!(sc->rge_flags & RGE_FLAG_MSI)) {
		if ((RGE_READ_4(sc, RGE_ISR) & sc->rge_intrs) == 0) {
			RGE_WRITE_4(sc, RGE_IMR, sc->rge_intrs);
			return (0);
		}
	}

	status = RGE_READ_4(sc, RGE_ISR);
	if (status == 0xffffffff)
		return (0);	/* the card is gone or asleep: not a system error to answer with rge_init */
	if (status)
		RGE_WRITE_4(sc, RGE_ISR, status);
	if (status & RGE_ISR_LINKCHG) {
		sc->sc_linkchg = 1;
		sc->sc_linkintrs++;
	}

	if (status & RGE_ISR_PCS_TIMEOUT)
		claimed = 1;

	rv = 0;
	if (status & sc->rge_intrs) {
		rv |= rge_rxeof(sc);
		rv |= rge_txeof(sc);

		if (status & RGE_ISR_SYSTEM_ERR) {
			rge_fault(sc);
			sc->sc_txdone(sc->sc_ctx);	/* an output queue that waited for the old ring goes on */
			return (1);
		}
		claimed = 1;
	}

	if (sc->rge_timerintr) {
		if (!rv) {
			/*
			 * Nothing needs to be processed, fallback
			 * to use TX/RX interrupts.
			 */
			rge_setup_intr(sc, RGE_IMTYPE_NONE);

			/*
			 * Recollect, mainly to avoid the possible
			 * race introduced by changing interrupt
			 * masks.
			 */
			rge_rxeof(sc);
			rge_txeof(sc);
		} else
			RGE_WRITE_4(sc, RGE_TIMERCNT, 1);
	} else if (rv) {
		/*
		 * Assume that using simulated interrupt moderation
		 * (hardware timer based) could reduce the interrupt
		 * rate.
		 */
		rge_setup_intr(sc, RGE_IMTYPE_SIM);
	}

	if (rv || (status & RGE_ISR_LINKCHG))
		sc->sc_idleintrs = 0;
	else if (++sc->sc_idleintrs > RGE_IDLE_INTRS)
		return (claimed);	/* a status bit that never clears: rge_tick turns them on again */
	RGE_WRITE_4(sc, RGE_IMR, sc->rge_intrs);

	return (claimed);
}

/*
 * For the log line of a port that finds no link and for the user's report: enough to tell a missing cable (nobody
 * answers) from a PHY that is not set up. The link bit latches a loss, so basic status is read twice.
 */
void
rge_phy_state(struct rge_softc *sc, struct rge_phystate *p)
{
	p->id = (uint32_t)rge_read_phy(sc, 0, MII_PHYIDR1) << 16 | rge_read_phy(sc, 0, MII_PHYIDR2);
	p->physt = RGE_READ_2(sc, RGE_PHYSTAT);
	rge_read_phy(sc, 0, MII_BMSR);
	p->bmsr = rge_read_phy(sc, 0, MII_BMSR);
	p->partner = rge_read_phy(sc, 0, MII_ANLPAR);
	p->partner1g = rge_read_phy(sc, 0, MII_100T2SR);
}

/* rge_tick's link check; the IOKit side polls rge_link_speed after it */
void
rge_tick(struct rge_softc *sc)
{
	rge_begin(sc, 500);
	sc->sc_link = rge_get_link_status(sc);
	sc->sc_waitfails = 0;
	if (sc->sc_idleintrs > RGE_IDLE_INTRS && sc->sc_running)
		RGE_WRITE_4(sc, RGE_IMR, sc->rge_intrs);
	sc->sc_idleintrs = 0;
}

/* The running chip reports a bus error or sends nothing any more: set it up again, at once the first time. If that did not
 * help for a minute it stays off, and rge_recover tries again after growing pauses. */
void
rge_fault(struct rge_softc *sc)
{
	if (anaTrouble(&sc->sc_card))
		rge_init(sc);
	else
		rge_stop(sc);
}

/* Once a second while the interface is on: notice a card that no longer answers, and set a stopped one up again. Returns 2
 * when it runs again, 1 when it has for a minute after the log said it does not, -1 when the log should say that (once). */
int
rge_recover(struct rge_softc *sc)
{
	int first;

	if (sc->sc_running) {
		if (!rge_gone(sc)) {
			anaFine(&sc->sc_card);
			if (sc->sc_goneSaid && !sc->sc_card.pause) {
				sc->sc_goneSaid = 0;
				return (1);
			}
			return (0);
		}
		rge_stop(sc);
	} else if (!anaAgain(&sc->sc_card))
		return (0);
	else if (rge_init(sc) == 0)
		return (2);
	anaFailed(&sc->sc_card);
	first = !sc->sc_goneSaid;
	sc->sc_goneSaid = 1;
	return (first ? -1 : 0);
}

/* the tally counter dump (rge_kstat_read) */
#define RGE_DTCCR_CMD		(1U << 3)
#define RGE_DTCCR_LO		0x10
#define RGE_DTCCR_HI		0x14

int
rge_stats_read(struct rge_softc *sc)
{
	uint32_t reg;
	uint8_t command;
	int tmo;

	command = RGE_READ_1(sc, RGE_CMD);
	if (!(command & RGE_CMD_RXENB) || command == 0xff)
		return (ENXIO);

	RGE_WRITE_4(sc, RGE_DTCCR_HI, (uint32_t)(sc->rge_stats_pa >> 32));
	RGE_READ_1(sc, RGE_CMD);
	RGE_WRITE_4(sc, RGE_DTCCR_LO, (uint32_t)sc->rge_stats_pa);
	RGE_WRITE_4(sc, RGE_DTCCR_LO, (uint32_t)sc->rge_stats_pa | RGE_DTCCR_CMD);

	tmo = 1000;
	do {
		reg = RGE_READ_4(sc, RGE_DTCCR_LO);
		if (!(reg & RGE_DTCCR_CMD))
			break;
		DELAY(10);
	} while (--tmo);

	return ((reg & RGE_DTCCR_CMD) ? ETIMEDOUT : 0);
}
