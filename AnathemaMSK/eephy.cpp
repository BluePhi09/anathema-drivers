/*	$OpenBSD: eephy.c,v 1.66 2024/06/26 01:40:49 jsg Exp $	*/
/*
 * Principal Author: Parag Patel
 * Copyright (c) 2001
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice unmodified, this list of conditions, and the following
 *    disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 *
 * Additional Copyright (c) 2001 by Traakan Software under same licence.
 * Secondary Author: Matthew Jacob
 * Secondary Author: Matthew Jacob
 */

/*
 * driver for the Marvell 88E1000 series external 1000/100/10-BT PHY.
 */

/*
 * Support added for the Marvell 88E1011 (Alaska) 1000/100/10baseTX and
 * 1000baseSX PHY.
 * Nathan Binkert <nate@openbsd.org>
 */

/*
 * mii_phy_setmedia(), mii_phy_auto(), mii_phy_tick(), mii_phy_reset(),
 * mii_phy_flowstatus() and mii_phy_update() below are from OpenBSD's
 * sys/dev/mii/mii_physubr.c, and eephy_probe() follows mii_attach() in
 * sys/dev/mii/mii.c:
 *	$OpenBSD: mii_physubr.c,v 1.46 2020/01/15 00:14:47 cheloha Exp $
 *	$OpenBSD: mii.c,v 1.24 2022/01/09 05:42:44 jsg Exp $
 *
 * Copyright (c) 1998, 1999, 2000 The NetBSD Foundation, Inc.
 * All rights reserved.
 *
 * This code is derived from software contributed to The NetBSD Foundation
 * by Jason R. Thorpe of the Numerical Aerospace Simulation Facility,
 * NASA Ames Research Center.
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

/*
 * AnathemaMSK: OpenBSD's eephy(4) for the PHY behind msk(4) only. The mii(4)
 * layer it plugs into (mii_softc, mii_data, ifmedia) is reduced to struct
 * msk_mii in the interface softc; there is one PHY instance, so the
 * isolate-other-instances paths are gone. The 88E1111/88E1112/88E1512
 * set-up in attach and the FDT register init are left out (those PHYs sit
 * behind other MACs). Media are AnathemaMSK's enum instead of ifmedia words.
 */

#include "msk_var.h"

#define printf(...)	IOLog(__VA_ARGS__)

#define EJUSTRETURN	(-2)

struct mii_phydesc {
	uint32_t	mpd_oui;
	uint32_t	mpd_model;
	const char	*mpd_name;
};

static const struct mii_phydesc eephys[] = {
	{ MII_OUI_MARVELL,		MII_MODEL_MARVELL_E1000_1,
	  "88E1000 1" },
	{ MII_OUI_MARVELL,		MII_MODEL_MARVELL_E1000_2,
	  "88E1000 2" },
	{ MII_OUI_MARVELL,		MII_MODEL_MARVELL_E1000_3,
	  "88E1000 3" },
	{ MII_OUI_MARVELL,		MII_MODEL_MARVELL_E1000_4,
	  "88E1000 4" },
	{ MII_OUI_MARVELL,		MII_MODEL_MARVELL_E1000S,
	  "88E1000S" },
	{ MII_OUI_MARVELL,		MII_MODEL_MARVELL_E1011,
	  "88E1011" },
	{ MII_OUI_MARVELL,		MII_MODEL_MARVELL_E1111,
	  "88E1111" },
	{ MII_OUI_MARVELL,		MII_MODEL_MARVELL_E1112,
	  "88E1112" },
	{ MII_OUI_MARVELL,		MII_MODEL_MARVELL_E1116,
	  "88E1116" },
	{ MII_OUI_MARVELL,		MII_MODEL_MARVELL_E1116R,
	  "88E1116R" },
	{ MII_OUI_MARVELL,		MII_MODEL_MARVELL_E1118,
	  "88E1118" },
	{ MII_OUI_MARVELL,		MII_MODEL_MARVELL_E1149,
	  "88E1149" },
	{ MII_OUI_MARVELL,		MII_MODEL_MARVELL_E1512,
	  "88E1512" },
	{ MII_OUI_MARVELL,		MII_MODEL_MARVELL_E1545,
	  "88E1545 Quad" },
	{ MII_OUI_MARVELL,		MII_MODEL_MARVELL_E3016,
	  "88E3016" },
	{ MII_OUI_MARVELL,		MII_MODEL_MARVELL_E3082,
	  "88E3082" },
	{ MII_OUI_MARVELL,		MII_MODEL_MARVELL_PHYG65G,
	  "PHYG65G" },
	{ MII_OUI_xxMARVELL,		MII_MODEL_xxMARVELL_E1000_5,
	  "88E1000 5" },
	{ MII_OUI_xxMARVELL,		MII_MODEL_xxMARVELL_E1000_6,
	  "88E1000 6" },
	{ MII_OUI_xxMARVELL,		MII_MODEL_xxMARVELL_E1000_7,
	  "88E1000 7" },
	{ MII_OUI_xxMARVELL,		MII_MODEL_xxMARVELL_E1111,
	  "88E1111" },

	{ 0,				0,
	  NULL },
};

static void	eephy_status(struct sk_if_softc *);
static int	mii_phy_auto(struct sk_if_softc *, int);
static int	mii_phy_tick(struct sk_if_softc *);
static void	mii_phy_setmedia(struct sk_if_softc *);
static int	mii_phy_flowstatus(struct sk_if_softc *);
static void	mii_phy_update(struct sk_if_softc *, int);

static const struct mii_phydesc *
mii_phy_match(int id1, int id2)
{
	const struct mii_phydesc *mpd;

	for (mpd = eephys; mpd->mpd_name != NULL; mpd++) {
		if (MII_OUI(id1, id2) == mpd->mpd_oui &&
		    MII_MODEL(id2) == mpd->mpd_model)
			return (mpd);
	}
	return (NULL);
}

/*
 * mii_attach(): find the PHY on the GMAC's SMI bus, then eephy_attach().
 * Returns 0 when an eephy was found.
 */
int
eephy_attach(struct sk_if_softc *sc_if)
{
	struct msk_mii *sc = &sc_if->sk_mii;
	const struct mii_phydesc *mpd = NULL;
	int bmsr, id1 = 0, id2 = 0, phyno;

	sc->mii_phy = -1;
	for (phyno = 0; phyno < 32; phyno++) {
		/* the MAC does not get at any PHY; msk_init tries again */
		if (sc_if->sk_softc->sk_waitfails >= MSK_DEAD_WAITS)
			break;
		/*
		 * Check to see if there is a PHY at this address.  Note,
		 * many braindead PHYs report 0/0 in their ID registers,
		 * so we test for media in the BMSR.
		 */
		bmsr = msk_miibus_readreg(sc_if, phyno, MII_BMSR);
		if (bmsr == 0 || bmsr == 0xffff ||
		    (bmsr & (BMSR_EXTSTAT|BMSR_MEDIAMASK)) == 0) {
			/* Assume no PHY at this address. */
			continue;
		}
		id1 = msk_miibus_readreg(sc_if, phyno, MII_PHYIDR1);
		id2 = msk_miibus_readreg(sc_if, phyno, MII_PHYIDR2);
		mpd = mii_phy_match(id1, id2);
		if (mpd != NULL)
			break;
	}
	if (mpd == NULL)
		return (ENXIO);

	sc->mii_phy = phyno;
	sc->mii_name = mpd->mpd_name;
	sc->mii_model = MII_MODEL(id2);
	sc->mii_rev = MII_REV(id2);

	/* XXX No loopback support yet, although the hardware can do it. */
	sc->mii_flags |= MIIF_NOLOOP;

	/* Make sure page 0 is selected. */
        PHY_WRITE(sc_if, E1000_EADR, 0);

	eephy_reset(sc_if);

	sc->mii_capabilities = PHY_READ(sc_if, E1000_SR) & 0xffffffff;
	if (sc->mii_capabilities & BMSR_EXTSTAT)
		sc->mii_extcapabilities = PHY_READ(sc_if, E1000_ESR);
	/* mii_phy_add_media */
	if (sc->mii_extcapabilities & (EXTSR_1000TFDX | EXTSR_1000THDX))
		sc->mii_flags |= MIIF_HAVE_GTCR;
	sc->mii_anegticks = (sc->mii_flags & MIIF_HAVE_GTCR) ?
	    MII_ANEGTICKS_GIGE : MII_ANEGTICKS;
	sc->mii_media_active = MSK_MEDIA_NONE;
	sc->mii_last_media = MSK_MEDIA_NONE;

	printf("%s: eephy at phy %d: %s, rev. %d\n", sc_if->sk_dvname,
	    phyno, mpd->mpd_name, sc->mii_rev);
	return (0);
}

void
eephy_reset(struct sk_if_softc *sc_if)
{
	struct msk_mii *sc = &sc_if->sk_mii;
	int reg, i;

	reg = PHY_READ(sc_if, E1000_CR);
	reg |= E1000_CR_RESET;
	PHY_WRITE(sc_if, E1000_CR, reg);

	for (i = 0; i < 500; i++) {
		anaWait(&sc_if->sk_softc->sk_card, 1);
		reg = PHY_READ(sc_if, E1000_CR);
		/* no answer: its registers read 0, and none of that is written back */
		if (sc_if->sk_softc->sk_waitfails)
			return;
		if (!(reg & E1000_CR_RESET))
			break;
	}

	/*
	 * Initialize PHY Specific Control Register.
	 */
	reg = PHY_READ(sc_if, E1000_SCR);

	/* Assert CRS on transmit. */
	reg |= E1000_SCR_ASSERT_CRS_ON_TX;

	/* Enable auto crossover. */
	switch (sc->mii_model) {
	case MII_MODEL_MARVELL_E3016:
	case MII_MODEL_MARVELL_E3082:
		/* Bits are in a different position.  */
		reg |= (E1000_SCR_AUTO_X_MODE >> 1);
		break;
	default:
		/* Automatic crossover causes problems for 1000baseX. */
		if (sc->mii_flags & MIIF_IS_1000X)
			reg &= ~E1000_SCR_AUTO_X_MODE;
		else
			reg |= E1000_SCR_AUTO_X_MODE;
	}

	/* Disable energy detect; only available on some models. */
	switch(sc->mii_model) {
	case MII_MODEL_MARVELL_E3016:
		reg &= ~E3000_SCR_EN_DETECT_MASK;
		break;
	case MII_MODEL_MARVELL_E1011:
	case MII_MODEL_MARVELL_E1111:
	case MII_MODEL_MARVELL_E1112:
	case MII_MODEL_MARVELL_E1512:
	case MII_MODEL_MARVELL_PHYG65G:
		reg &= ~E1000_SCR_EN_DETECT_MASK;
		break;
	}

	/* Enable scrambler if necessary. */
	if (sc->mii_model == MII_MODEL_MARVELL_E3016)
		reg &= ~E3000_SCR_SCRAMBLER_DISABLE;

	/*
	 * Store next page in the Link Partner Next Page register for
	 * compatibility with 802.3ab.
	 */
	if (sc->mii_model == MII_MODEL_MARVELL_E3016)
		reg |= E3000_SCR_REG8_NEXT_PAGE;

	if (sc_if->sk_softc->sk_waitfails)
		return;
	PHY_WRITE(sc_if, E1000_SCR, reg);

	if (sc->mii_model != MII_MODEL_MARVELL_E1512 &&
	    sc->mii_model != MII_MODEL_MARVELL_E1545) {
		/* 25 MHz TX_CLK should always work. */
		reg = PHY_READ(sc_if, E1000_ESCR);
		if (sc_if->sk_softc->sk_waitfails)
			return;
		reg |= E1000_ESCR_TX_CLK_25;
		PHY_WRITE(sc_if, E1000_ESCR, reg);
	}

	/* Configure LEDs if they were left unconfigured. */
	if (sc->mii_model == MII_MODEL_MARVELL_E3016 &&
	    PHY_READ(sc_if, 0x16) == 0) {
		reg = (0x0b << 8) | (0x05 << 4) | 0x04;	/* XXX */
		PHY_WRITE(sc_if, 0x16, reg);
	}

	/*
	 * Do a software reset for these settings to take effect.
	 */
	reg = PHY_READ(sc_if, E1000_CR);
	PHY_WRITE(sc_if, E1000_CR, reg | E1000_CR_RESET);
}

int
eephy_service(struct sk_if_softc *sc_if, int cmd)
{
	struct msk_mii *sc = &sc_if->sk_mii;
	int bmcr;

	if (sc->mii_phy < 0)
		return (ENXIO);

	switch (cmd) {
	case MII_POLLSTAT:
		break;

	case MII_MEDIACHG:
		/*
		 * If the interface is not up, don't do anything.
		 */
		if ((sc_if->if_flags & IFF_UP) == 0)
			break;

		mii_phy_setmedia(sc_if);

		/*
		 * If autonegotiation is not enabled, we need a
		 * software reset for the settings to take effect.
		 */
		if (sc->mii_media_sel != MSK_MEDIA_AUTO) {
			bmcr = PHY_READ(sc_if, E1000_CR);
			PHY_WRITE(sc_if, E1000_CR, bmcr | E1000_CR_RESET);
		}
		break;

	case MII_TICK:
		if (mii_phy_tick(sc_if) == EJUSTRETURN)
                        return (0);
		break;

	case MII_DOWN:
		/* mii_phy_down: cancel a pending autonegotiation */
		sc->mii_flags &= ~MIIF_DOINGAUTO;
                return (0);
	}

	/* Update the media status. */
	eephy_status(sc_if);

	/* Callback if something changed. */
	mii_phy_update(sc_if, cmd);
	return (0);
}

static void
eephy_status(struct sk_if_softc *sc_if)
{
	struct msk_mii *sc = &sc_if->sk_mii;
	int gsr, ssr;

	(void)PHY_READ(sc_if, E1000_CR);
	ssr = PHY_READ(sc_if, E1000_SSR);
	/* no answer says nothing about the link; a PHY that stays silent gets the chip reset */
	if (sc_if->sk_softc->sk_waitfails)
		return;

	sc->mii_link = 0;
	sc->mii_fdx = 0;
	sc->mii_master = 0;
	sc->mii_flow = 0;

	if (ssr & E1000_SSR_LINK)
		sc->mii_link = 1;

	if (!(ssr & E1000_SSR_SPD_DPLX_RESOLVED)) {
		/* Erg, still trying, I guess... */
		sc->mii_media_active = MSK_MEDIA_NONE;
		return;
	}

	if (ssr & E1000_SSR_1000MBS)
		sc->mii_media_active = MSK_MEDIA_1000;
	else if (ssr & E1000_SSR_100MBS)
		sc->mii_media_active = MSK_MEDIA_100;
	else
		sc->mii_media_active = MSK_MEDIA_10;

	if (ssr & E1000_SSR_DUPLEX) {
		sc->mii_fdx = 1;
		sc->mii_flow = mii_phy_flowstatus(sc_if);
	}

	if (sc->mii_media_active == MSK_MEDIA_1000) {
		gsr = PHY_READ(sc_if, E1000_1GSR) | PHY_READ(sc_if, E1000_1GSR);
		if (gsr & E1000_1GSR_MS_CONFIG_RES)
			sc->mii_master = 1;
	}
}

/* ---- from mii_physubr.c */

static void
mii_phy_setmedia(struct sk_if_softc *sc_if)
{
	struct msk_mii *sc = &sc_if->sk_mii;
	int bmcr, anar, gtcr;

	if (sc->mii_media_sel == MSK_MEDIA_AUTO) {
		if ((PHY_READ(sc_if, MII_BMCR) & BMCR_AUTOEN) == 0 ||
		    (sc->mii_flags & MIIF_FORCEANEG))
			(void) mii_phy_auto(sc_if, 1);
		return;
	}

	/* mii_media_table for the fixed media */
	anar = ANAR_CSMA;
	gtcr = 0;
	switch (sc->mii_media_sel) {
	case MSK_MEDIA_1000:
		bmcr = BMCR_S1000;
		gtcr = sc->mii_media_sel_fdx ? GTCR_ADV_1000TFDX :
		    GTCR_ADV_1000THDX;
		break;
	case MSK_MEDIA_100:
		bmcr = BMCR_S100;
		anar |= sc->mii_media_sel_fdx ? ANAR_TX_FD : ANAR_TX;
		break;
	default:
		bmcr = BMCR_S10;
		anar |= sc->mii_media_sel_fdx ? ANAR_10_FD : ANAR_10;
		break;
	}
	if (sc->mii_media_sel_fdx)
		bmcr |= BMCR_FDX;

	PHY_WRITE(sc_if, MII_ANAR, anar);
	PHY_WRITE(sc_if, MII_BMCR, bmcr);
	if (sc->mii_flags & MIIF_HAVE_GTCR)
		PHY_WRITE(sc_if, MII_100T2CR, gtcr);
}

static int
mii_phy_auto(struct sk_if_softc *sc_if, int waitfor)
{
	struct msk_mii *sc = &sc_if->sk_mii;
	int bmsr, i;

	if ((sc->mii_flags & MIIF_DOINGAUTO) == 0) {
		uint16_t anar;

		anar = BMSR_MEDIA_TO_ANAR(sc->mii_capabilities) |
		    ANAR_CSMA;
		/*
		 * Most 100baseTX PHY's only support symmetric
		 * PAUSE, so we don't advertise asymmetric
		 * PAUSE unless we also have 1000baseT capability.
		 */
		if (sc->mii_flags & MIIF_DOPAUSE) {
			if (sc->mii_capabilities & BMSR_100TXFDX)
				anar |= ANAR_FC;
			if (sc->mii_extcapabilities & EXTSR_1000TFDX)
				anar |= ANAR_PAUSE_TOWARDS;
		}
		PHY_WRITE(sc_if, MII_ANAR, anar);
		if (sc->mii_flags & MIIF_HAVE_GTCR) {
			uint16_t gtcr = 0;

			if (sc->mii_extcapabilities & EXTSR_1000TFDX)
				gtcr |= GTCR_ADV_1000TFDX;
			if (sc->mii_extcapabilities & EXTSR_1000THDX)
				gtcr |= GTCR_ADV_1000THDX;

			PHY_WRITE(sc_if, MII_100T2CR, gtcr);
		}
		PHY_WRITE(sc_if, MII_BMCR, BMCR_AUTOEN | BMCR_STARTNEG);
	}

	if (waitfor) {
		/* Wait 500ms for it to complete. */
		for (i = 0; i < 500; i++) {
			if ((bmsr = PHY_READ(sc_if, MII_BMSR)) & BMSR_ACOMP)
				return (0);
			anaWait(&sc_if->sk_softc->sk_card, 1000);
		}

		return (EIO);
	}

	/*
	 * Just let it finish asynchronously; the next tick looks at the
	 * result (msk_tick does what mii_phy_auto_timeout did after 500 ms).
	 */
	sc->mii_flags |= MIIF_DOINGAUTO;
	return (EJUSTRETURN);
}

static int
mii_phy_tick(struct sk_if_softc *sc_if)
{
	struct msk_mii *sc = &sc_if->sk_mii;
	int reg;

	/* Just bail now if the interface is down. */
	if ((sc_if->if_flags & IFF_UP) == 0)
		return (EJUSTRETURN);

	/*
	 * If we're not doing autonegotiation, we don't need to do
	 * any extra work here.  However, we need to check the link
	 * status so we can generate an announcement if the status
	 * changes.
	 */
	if (sc->mii_media_sel != MSK_MEDIA_AUTO)
		return (0);

	/* Read the status register twice; BMSR_LINK is latch-low. */
	reg = PHY_READ(sc_if, MII_BMSR) | PHY_READ(sc_if, MII_BMSR);
	if (reg & BMSR_LINK) {
		/*
		 * See above.
		 */
		return (0);
	}

	/*
	 * Only retry autonegotiation every mii_anegticks seconds.
	 */
	if (!sc->mii_anegticks)
		sc->mii_anegticks = MII_ANEGTICKS;

	if (++sc->mii_ticks <= sc->mii_anegticks)
		return (EJUSTRETURN);

	sc->mii_ticks = 0;
	eephy_reset(sc_if);

	if (mii_phy_auto(sc_if, 0) == EJUSTRETURN)
		return (EJUSTRETURN);

	/*
	 * Might need to generate a status message if autonegotiation
	 * failed.
	 */
	return (0);
}

static int
mii_phy_flowstatus(struct sk_if_softc *sc_if)
{
	struct msk_mii *sc = &sc_if->sk_mii;
	int anar, anlpar;

	if ((sc->mii_flags & MIIF_DOPAUSE) == 0)
		return (0);

	anar = PHY_READ(sc_if, MII_ANAR);
	anlpar = PHY_READ(sc_if, MII_ANLPAR);

	/* 1: symmetric pause, 2: TX pause only, 3: RX pause only */
	if ((anar & ANAR_PAUSE_SYM) & (anlpar & ANLPAR_PAUSE_SYM))
		return (1);

	if ((anar & ANAR_PAUSE_SYM) == 0) {
		if ((anar & ANAR_PAUSE_ASYM) &&
		    ((anlpar & ANLPAR_PAUSE_TOWARDS) == ANLPAR_PAUSE_TOWARDS))
			return (2);
		else
			return (0);
	}

	if ((anar & ANAR_PAUSE_ASYM) == 0) {
		if (anlpar & ANLPAR_PAUSE_SYM)
			return (1);
		else
			return (0);
	}

	switch ((anlpar & ANLPAR_PAUSE_TOWARDS)) {
	case ANLPAR_PAUSE_NONE:
		return (0);

	case ANLPAR_PAUSE_ASYM:
		return (3);

	default:
		return (1);
	}
	/* NOTREACHED */
}

static void
mii_phy_update(struct sk_if_softc *sc_if, int cmd)
{
	struct msk_mii *sc = &sc_if->sk_mii;

	if (sc->mii_media_active != sc->mii_last_media ||
	    sc->mii_fdx != sc->mii_last_fdx ||
	    sc->mii_link != sc->mii_last_link ||
	    cmd == MII_MEDIACHG) {
		msk_miibus_statchg(sc_if);
		sc->mii_last_media = sc->mii_media_active;
		sc->mii_last_fdx = sc->mii_fdx;
		sc->mii_last_link = sc->mii_link;
	}
}
