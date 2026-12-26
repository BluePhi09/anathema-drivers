/*	$OpenBSD: brgphy.c,v 1.109 2024/04/13 23:44:11 jsg Exp $	*/

/*
 * Copyright (c) 2000
 *	Bill Paul <wpaul@ee.columbia.edu>.  All rights reserved.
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
 * $FreeBSD: brgphy.c,v 1.8 2002/03/22 06:38:52 wpaul Exp $
 */

/*
 * mii_phy_reset(), mii_phy_flowstatus() and mii_phy_update() below come from
 * OpenBSD's sys/dev/mii/mii_physubr.c:
 *	$OpenBSD: mii_physubr.c,v 1.46 2020/01/15 00:14:47 cheloha Exp $
 *	$NetBSD: mii_physubr.c,v 1.20 2001/04/13 23:30:09 thorpej Exp $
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
 * AnathemaBGE: the copper paths of brgphy(4) that bge(4) takes for the
 * BCM57765 family's internal PHY (brgphy_reset_bge() returns early for the
 * BCM57765 model, so no DSP fixups apply), with the ifmedia words replaced
 * by enum bge_media in struct bge_softc. MIIF_DOPAUSE is set, as bge(4)
 * attaches its PHY with it; MIIF_NOISOLATE as brgphy_attach() sets it.
 */

#include "bge_var.h"

#define PHY_READ(sc, reg)	bge_miibus_readreg((sc), (sc)->bge_phy_addr, (reg))
#define PHY_WRITE(sc, reg, val)	bge_miibus_writereg((sc), (sc)->bge_phy_addr, (reg), (val))

#define MII_ANEGTICKS_GIGE	10
#define BMSR_100T4		0x8000
#define BMSR_MEDIAMASK		(BMSR_100T4|BMSR_100TXFDX|BMSR_100TXHDX| \
				 BMSR_10TFDX|BMSR_10THDX)
#define BMSR_MEDIA_TO_ANAR(x)	(((x) & BMSR_MEDIAMASK) >> 6)
#define ANAR_PAUSE_SYM		ANAR_FC
#define ANLPAR_PAUSE_SYM	0x0400
#define ANLPAR_PAUSE_ASYM	0x0800
#define ANLPAR_PAUSE_TOWARDS	0x0c00
#define ANLPAR_PAUSE_NONE	0x0000

static void
mii_phy_reset(struct bge_softc *sc)
{
	int reg, i;

	reg = BMCR_RESET;	/* MIIF_NOISOLATE */
	PHY_WRITE(sc, MII_BMCR, reg);

	/*
	 * It is best to allow a little time for the reset to settle
	 * in before we start polling the BMCR again.  Notably, the
	 * DP83840A manual states that there should be a 500us delay
	 * between asserting software reset and attempting MII serial
	 * operations.  Also, a DP83815 can get into a bad state on
	 * cable removal and reinsertion if we do not delay here.
	 */
	delay(500);

	/* Wait another 100ms for it to complete. */
	for (i = 0; i < 100 && BGE_WAITS(sc); i++) {
		reg = PHY_READ(sc, MII_BMCR);
		if ((reg & BMCR_RESET) == 0)
			break;
		delay(1000);
	}
}

static int
mii_phy_flowstatus(struct bge_softc *sc)
{
	int anar, anlpar;

	anar = PHY_READ(sc, MII_ANAR);
	anlpar = PHY_READ(sc, MII_ANLPAR);

	if ((anar & ANAR_PAUSE_SYM) & (anlpar & ANLPAR_PAUSE_SYM))
		return (BGE_FLOW_TXPAUSE|BGE_FLOW_RXPAUSE);

	if ((anar & ANAR_PAUSE_SYM) == 0) {
		if ((anar & ANAR_PAUSE_ASYM) &&
		    ((anlpar & ANLPAR_PAUSE_TOWARDS) == ANLPAR_PAUSE_TOWARDS))
			return (BGE_FLOW_TXPAUSE);
		else
			return (0);
	}

	if ((anar & ANAR_PAUSE_ASYM) == 0) {
		if (anlpar & ANLPAR_PAUSE_SYM)
			return (BGE_FLOW_TXPAUSE|BGE_FLOW_RXPAUSE);
		else
			return (0);
	}

	switch ((anlpar & ANLPAR_PAUSE_TOWARDS)) {
	case ANLPAR_PAUSE_NONE:
		return (0);

	case ANLPAR_PAUSE_ASYM:
		return (BGE_FLOW_RXPAUSE);

	default:
		return (BGE_FLOW_RXPAUSE|BGE_FLOW_TXPAUSE);
	}
	/* NOTREACHED */
}

static void
mii_phy_update(struct bge_softc *sc, int cmd)
{
	if (sc->mii_prev_active != sc->mii_media_active ||
	    sc->mii_prev_fdx != sc->mii_fdx ||
	    sc->mii_prev_status != sc->mii_media_status_active ||
	    cmd == MII_MEDIACHG) {
		bge_miibus_statchg(sc);
		sc->mii_prev_active = sc->mii_media_active;
		sc->mii_prev_fdx = sc->mii_fdx;
		sc->mii_prev_status = sc->mii_media_status_active;
	}
}

static void
brgphy_copper_status(struct bge_softc *sc)
{
	int bmcr, bmsr;

	sc->mii_media_status_active = 0;
	sc->mii_media_active = BGE_MEDIA_NONE;
	sc->mii_fdx = 0;
	sc->mii_master = 0;
	sc->mii_flow = 0;
	sc->mii_loop = 0;

	bmsr = PHY_READ(sc, MII_BMSR) | PHY_READ(sc, MII_BMSR);
	if (bmsr & BMSR_LINK)
		sc->mii_media_status_active = 1;

	bmcr = PHY_READ(sc, MII_BMCR);
	if (bmcr & BMCR_LOOP)
		sc->mii_loop = 1;

	if (bmcr & BMCR_AUTOEN) {
		int auxsts;

		if ((bmsr & BMSR_ACOMP) == 0) {
			/* Erg, still trying, I guess... */
			sc->mii_media_active = BGE_MEDIA_NONE;
			return;
		}

		auxsts = PHY_READ(sc, BRGPHY_MII_AUXSTS);

		switch (auxsts & BRGPHY_AUXSTS_AN_RES) {
		case BRGPHY_RES_1000FD:
			sc->mii_media_active = BGE_MEDIA_1000;
			sc->mii_fdx = 1;
			break;
		case BRGPHY_RES_1000HD:
			sc->mii_media_active = BGE_MEDIA_1000;
			break;
		case BRGPHY_RES_100FD:
			sc->mii_media_active = BGE_MEDIA_100;
			sc->mii_fdx = 1;
			break;
		case BRGPHY_RES_100T4:
		case BRGPHY_RES_100HD:
			sc->mii_media_active = BGE_MEDIA_100;
			break;
		case BRGPHY_RES_10FD:
			sc->mii_media_active = BGE_MEDIA_10;
			sc->mii_fdx = 1;
			break;
		case BRGPHY_RES_10HD:
			sc->mii_media_active = BGE_MEDIA_10;
			break;
		default:
			sc->mii_media_active = BGE_MEDIA_NONE;
			return;
		}

		if (sc->mii_fdx)
			sc->mii_flow = mii_phy_flowstatus(sc);

		if (sc->mii_media_active == BGE_MEDIA_1000) {
			if (PHY_READ(sc, MII_100T2SR) & GTSR_MS_RES)
				sc->mii_master = 1;
		}
	} else {
		sc->mii_media_active = sc->mii_media_sel;
		sc->mii_fdx = sc->mii_media_sel_fdx;
	}
}

static int
brgphy_mii_phy_auto(struct bge_softc *sc)
{
	int anar, ktcr = 0;

	brgphy_reset(sc);

	anar = BMSR_MEDIA_TO_ANAR(sc->mii_capabilities) | ANAR_CSMA;
	anar |= ANAR_PAUSE_ASYM | ANAR_FC;	/* MIIF_DOPAUSE */
	PHY_WRITE(sc, MII_ANAR, anar);

	/* Enable speed in the 1000baseT control register */
	ktcr = GTCR_ADV_1000TFDX | GTCR_ADV_1000THDX;
	PHY_WRITE(sc, MII_100T2CR, ktcr);
	ktcr = PHY_READ(sc, MII_100T2CR);

	/* Start autonegotiation */
	PHY_WRITE(sc, MII_BMCR, BMCR_AUTOEN | BMCR_STARTNEG);
	PHY_WRITE(sc, BRGPHY_MII_IMR, 0xFF00);

	return (EJUSTRETURN);
}

/* Enable loopback to force the link down. */
static void
brgphy_loop(struct bge_softc *sc)
{
	u_int32_t bmsr;
	int i;

	PHY_WRITE(sc, MII_BMCR, BMCR_LOOP);
	for (i = 0; i < 15000 && BGE_WAITS(sc); i++) {
		bmsr = PHY_READ(sc, MII_BMSR);
		if (!(bmsr & BMSR_LINK))
			break;
		DELAY(10);
	}
}

void
brgphy_reset(struct bge_softc *sc)
{
	mii_phy_reset(sc);
	/* brgphy_reset_bge(): nothing to do for the BCM57765 PHY */
}

void
brgphy_attach(struct bge_softc *sc)
{
	sc->mii_anegticks = MII_ANEGTICKS_GIGE;

	brgphy_reset(sc);

	sc->mii_capabilities = PHY_READ(sc, MII_BMSR);
	if (sc->mii_capabilities & BMSR_EXTSTAT)
		sc->mii_extcapabilities = PHY_READ(sc, MII_EXTSR);

	sc->mii_media_sel = BGE_MEDIA_AUTO;
	sc->mii_prev_active = -1;
}

int
brgphy_service(struct bge_softc *sc, int cmd)
{
	int reg, speed = 0, gig;

	switch (cmd) {
	case MII_POLLSTAT:
		break;

	case MII_MEDIACHG:
		/*
		 * If the interface is not up, don't do anything.
		 */
		if (!sc->sc_up)
			break;

		brgphy_reset(sc); /* XXX hardware bug work-around */

		switch (sc->mii_media_sel) {
		case BGE_MEDIA_AUTO:
			(void) brgphy_mii_phy_auto(sc);
			break;
		case BGE_MEDIA_1000:
			speed = BMCR_S1000;
			goto setit;
		case BGE_MEDIA_100:
			speed = BMCR_S100;
			goto setit;
		case BGE_MEDIA_10:
			speed = BMCR_S10;
setit:
			brgphy_loop(sc);
			if (sc->mii_media_sel_fdx) {
				speed |= BMCR_FDX;
				gig = GTCR_ADV_1000TFDX;
			} else {
				gig = GTCR_ADV_1000THDX;
			}

			PHY_WRITE(sc, MII_100T2CR, 0);
			PHY_WRITE(sc, MII_ANAR, ANAR_CSMA);
			PHY_WRITE(sc, MII_BMCR, speed);

			if (sc->mii_media_sel != BGE_MEDIA_1000)
				break;

			PHY_WRITE(sc, MII_100T2CR, gig);
			PHY_WRITE(sc, MII_BMCR,
			    speed|BMCR_AUTOEN|BMCR_STARTNEG);
			break;
		default:
			return (EINVAL);
		}
		break;

	case MII_TICK:
		/*
		 * Is the interface even up?
		 */
		if (!sc->sc_up)
			return (0);

		/*
		 * Only used for autonegotiation.
		 */
		if (sc->mii_media_sel != BGE_MEDIA_AUTO)
			break;

		/*
		 * Check to see if we have link.  If we do, we don't
		 * need to restart the autonegotiation process.  Read
		 * the BMSR twice in case it's latched.
		 */
		reg = PHY_READ(sc, MII_BMSR) | PHY_READ(sc, MII_BMSR);
		if (reg & BMSR_LINK) {
			sc->mii_ticks = 0;	/* Reset autoneg timer. */
			break;
		}

		/*
		 * Only retry autonegotiation every mii_anegticks seconds.
		 */
		if (++sc->mii_ticks <= sc->mii_anegticks)
			break;

		sc->mii_ticks = 0;
		brgphy_mii_phy_auto(sc);
		break;
	}

	/* Update the media status. */
	brgphy_copper_status(sc);

	/* Callback if something changed. */
	mii_phy_update(sc, cmd);

	return (0);
}
