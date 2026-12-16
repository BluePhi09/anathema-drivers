/*	$OpenBSD: rgephy.c,v 1.43 2023/04/05 10:45:07 kettenis Exp $	*/
/*
 * Copyright (c) 2003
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
 * $FreeBSD: rgephy.c,v 1.5 2004/05/30 17:57:40 phk Exp $
 */

/*
 * mii_phy_reset() below is from OpenBSD's sys/dev/mii/mii_physubr.c:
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
 * Driver for the Realtek 8169S/8110S internal 10/100/1000 PHY.
 *
 * AnathemaRE: OpenBSD's rgephy(4) for the PHY behind re(4) only. The mii(4)
 * layer it plugs into (mii_softc, mii_data, ifmedia) is reduced to fields in
 * struct rl_softc; the parent is always "re", so the paths for other parents
 * (ure) and the RTL8211F MII delay setup (only for SoC MACs) are left out.
 */

#include <IOKit/IOLib.h>
#include "re_var.h"

#define DELAY(us)	IODelay(us)
#define RE_LOG(sc, fmt, ...) IOLog("%s: " fmt "\n", (sc)->sc_name, ##__VA_ARGS__)

static inline int
PHY_READ(struct rl_softc *sc, int reg)
{
	return (re_gmii_readreg(sc, RE_PHY_ADDR, reg));
}

static inline void
PHY_WRITE(struct rl_softc *sc, int reg, int val)
{
	re_gmii_writereg(sc, RE_PHY_ADDR, reg, val);
}

static int	rgephy_mii_phy_auto(struct rl_softc *);
static void	rgephy_loop(struct rl_softc *);
static void	rgephy_load_dspcode(struct rl_softc *);
static void	rgephy_reset(struct rl_softc *);

struct mii_phydesc {
	uint32_t	mpd_oui;
	uint32_t	mpd_model;
	const char	*mpd_name;
};

static const struct mii_phydesc rgephys[] = {
	{ MII_OUI_REALTEK2,		MII_MODEL_xxREALTEK_RTL8169S,
	  "RTL8169S/8110S/8211" },
	{ MII_OUI_xxREALTEK,		MII_MODEL_xxREALTEK_RTL8169S,
	  "RTL8169S/8110S/8211" },
	{ MII_OUI_xxREALTEK,		MII_MODEL_xxREALTEK_RTL8251,
	  "RTL8251" },
	{ MII_OUI_xxREALTEK,		MII_MODEL_xxREALTEK_RTL8211FVD,
	  "RTL8211F-VD" },

	{ 0,			0,
	  NULL },
};

#define	sc_model(sc)	MII_MODEL((sc)->mii_id2)
#define	sc_rev(sc)	MII_REV((sc)->mii_id2)

void
rgephy_attach(struct rl_softc *sc)
{
	const struct mii_phydesc *mpd;
	uint32_t oui;

	sc->mii_id1 = PHY_READ(sc, MII_PHYIDR1);
	sc->mii_id2 = PHY_READ(sc, MII_PHYIDR2);
	oui = MII_OUI(sc->mii_id1, sc->mii_id2);

	for (mpd = rgephys; mpd->mpd_name != NULL; mpd++)
		if (mpd->mpd_oui == oui && mpd->mpd_model == sc_model(sc))
			break;
	/* OpenBSD would attach a generic PHY driver; rgephy's logic is generic enough */
	RE_LOG(sc, "PHY %s, rev. %d (id %04x:%04x)",
	    mpd->mpd_name ? mpd->mpd_name : "unknown", sc_rev(sc),
	    sc->mii_id1, sc->mii_id2);

	sc->mii_anegticks = MII_ANEGTICKS_GIGE;

	sc->mii_flags |= MIIF_NOISOLATE;

	sc->mii_capabilities = PHY_READ(sc, MII_BMSR);

	if (sc->mii_capabilities & BMSR_EXTSTAT)
		sc->mii_extcapabilities = PHY_READ(sc, MII_EXTSR);

	rgephy_reset(sc);
}

int
rgephy_service(struct rl_softc *sc, int cmd)
{
	int anar, reg, speed, gig = 0;

	switch (cmd) {
	case MII_POLLSTAT:
		break;

	case MII_MEDIACHG:
		/*
		 * If the interface is not up, don't do anything.
		 */
		if (!sc->sc_up)
			break;

		rgephy_reset(sc);	/* XXX hardware bug work-around */

		anar = PHY_READ(sc, MII_ANAR);
		anar &= ~(ANAR_TX_FD | ANAR_TX | ANAR_10_FD | ANAR_10);

		switch (sc->mii_media_sel) {
		case RE_MEDIA_AUTO:
		default:
			(void) rgephy_mii_phy_auto(sc);
			break;
		case RE_MEDIA_1000:
			speed = BMCR_S1000;
			goto setit;
		case RE_MEDIA_100:
			speed = BMCR_S100;
			anar |= ANAR_TX_FD | ANAR_TX;
			goto setit;
		case RE_MEDIA_10:
			speed = BMCR_S10;
			anar |= ANAR_10_FD | ANAR_10;
setit:
			rgephy_loop(sc);
			if (sc->mii_media_sel_fdx) {
				speed |= BMCR_FDX;
				if (sc->mii_media_sel == RE_MEDIA_1000)
					gig = GTCR_ADV_1000TFDX;
				anar &= ~(ANAR_TX | ANAR_10);
			} else {
				if (sc->mii_media_sel == RE_MEDIA_1000)
					gig = GTCR_ADV_1000THDX;
				anar &=
				    ~(ANAR_TX_FD | ANAR_10_FD);
			}

			PHY_WRITE(sc, MII_100T2CR, gig);
			PHY_WRITE(sc, MII_BMCR, speed | BMCR_AUTOEN |
			  BMCR_STARTNEG);
			PHY_WRITE(sc, MII_ANAR, anar);
			break;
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
		if (sc->mii_media_sel != RE_MEDIA_AUTO)
			break;

		/*
		 * Check to see if we have link.  If we do, we don't
		 * need to restart the autonegotiation process.
		 */
		reg = PHY_READ(sc, RL_GMEDIASTAT);
		if (reg & RL_GMEDIASTAT_LINK) {
			sc->mii_ticks = 0;
			break;
		}

		/*
	 	 * Only retry autonegotiation every mii_anegticks seconds.
		 */
		if (++sc->mii_ticks <= sc->mii_anegticks)
			break;

		sc->mii_ticks = 0;
		rgephy_mii_phy_auto(sc);
		break;
	}

	/* Update the media status. */
	rgephy_status(sc);

	/*
	 * Callback if something changed. Note that we need to poke
	 * the DSP on the Realtek PHYs if the media changes.
	 *
	 */
	if (sc->mii_media_active != sc->mii_last_media ||
	    sc->mii_fdx != sc->mii_last_fdx ||
	    sc->mii_active != sc->mii_last_active ||
	    cmd == MII_MEDIACHG)
		rgephy_load_dspcode(sc);

	/* Callback if something changed (OpenBSD: mii_phy_update). */
	if (sc->mii_media_active != sc->mii_last_media ||
	    sc->mii_fdx != sc->mii_last_fdx ||
	    sc->mii_active != sc->mii_last_active ||
	    cmd == MII_MEDIACHG) {
		re_miibus_statchg(sc);
		sc->mii_last_media = sc->mii_media_active;
		sc->mii_last_fdx = sc->mii_fdx;
		sc->mii_last_active = sc->mii_active;
	}

	return (0);
}

void
rgephy_status(struct rl_softc *sc)
{
	int bmsr, bmcr, gtsr;

	sc->mii_valid = 1;
	sc->mii_active = 0;
	sc->mii_master = 0;
	sc->mii_fdx = 0;
	sc->mii_media_active = RE_MEDIA_NONE;

	bmsr = PHY_READ(sc, RL_GMEDIASTAT);
	if (bmsr & RL_GMEDIASTAT_LINK)
		sc->mii_active = 1;

	bmsr = PHY_READ(sc, MII_BMSR);

	bmcr = PHY_READ(sc, MII_BMCR);

	if (bmcr & BMCR_AUTOEN) {
		if ((bmsr & BMSR_ACOMP) == 0) {
			/* Erg, still trying, I guess... */
			return;
		}
	}

	bmsr = PHY_READ(sc, RL_GMEDIASTAT);
	if (bmsr & RL_GMEDIASTAT_1000MBPS)
		sc->mii_media_active = RE_MEDIA_1000;
	else if (bmsr & RL_GMEDIASTAT_100MBPS)
		sc->mii_media_active = RE_MEDIA_100;
	else if (bmsr & RL_GMEDIASTAT_10MBPS)
		sc->mii_media_active = RE_MEDIA_10;

	if (bmsr & RL_GMEDIASTAT_FDX)
		sc->mii_fdx = 1;

	gtsr = PHY_READ(sc, MII_100T2SR);
	if (sc->mii_media_active == RE_MEDIA_1000 &&
	    gtsr & GTSR_MS_RES)
		sc->mii_master = 1;
}


static int
rgephy_mii_phy_auto(struct rl_softc *sc)
{
	int anar;

	rgephy_loop(sc);
	rgephy_reset(sc);

	anar = BMSR_MEDIA_TO_ANAR(sc->mii_capabilities) | ANAR_CSMA;
	if (sc->mii_flags & MIIF_DOPAUSE)
		anar |= ANAR_FC | ANAR_X_PAUSE_ASYM;

	PHY_WRITE(sc, MII_ANAR, anar);
	DELAY(1000);
	PHY_WRITE(sc, MII_100T2CR, GTCR_ADV_1000THDX | GTCR_ADV_1000TFDX);
	DELAY(1000);
	PHY_WRITE(sc, MII_BMCR, BMCR_AUTOEN | BMCR_STARTNEG);
	DELAY(100);

	return (0);
}

static void
rgephy_loop(struct rl_softc *sc)
{
	u_int32_t bmsr;
	int i;

	if (sc_model(sc) == MII_MODEL_xxREALTEK_RTL8169S &&
	    sc_rev(sc) < 2) {
		PHY_WRITE(sc, MII_BMCR, BMCR_PDOWN);
		DELAY(1000);
	}

	for (i = 0; i < 15000; i++) {
		bmsr = PHY_READ(sc, MII_BMSR);
		if (!(bmsr & BMSR_LINK))
			break;
		DELAY(10);
	}
}

#define PHY_SETBIT(x, y, z) \
	PHY_WRITE(x, y, (PHY_READ(x, y) | (z)))
#define PHY_CLRBIT(x, y, z) \
	PHY_WRITE(x, y, (PHY_READ(x, y) & ~(z)))

/*
 * Initialize Realtek PHY per the datasheet. The DSP in the PHYs of
 * existing revisions of the 8169S/8110S chips need to be tuned in
 * order to reliably negotiate a 1000Mbps link. This is only needed
 * for rev 0 and rev 1 of the PHY. Later versions work without
 * any fixups.
 */
static void
rgephy_load_dspcode(struct rl_softc *sc)
{
	int val;

	if (sc_model(sc) != MII_MODEL_xxREALTEK_RTL8169S ||
	    sc_rev(sc) > 1)
		return;

	PHY_WRITE(sc, 31, 0x0001);
	PHY_WRITE(sc, 21, 0x1000);
	PHY_WRITE(sc, 24, 0x65C7);
	PHY_CLRBIT(sc, 4, 0x0800);
	val = PHY_READ(sc, 4) & 0xFFF;
	PHY_WRITE(sc, 4, val);
	PHY_WRITE(sc, 3, 0x00A1);
	PHY_WRITE(sc, 2, 0x0008);
	PHY_WRITE(sc, 1, 0x1020);
	PHY_WRITE(sc, 0, 0x1000);
	PHY_SETBIT(sc, 4, 0x0800);
	PHY_CLRBIT(sc, 4, 0x0800);
	val = (PHY_READ(sc, 4) & 0xFFF) | 0x7000;
	PHY_WRITE(sc, 4, val);
	PHY_WRITE(sc, 3, 0xFF41);
	PHY_WRITE(sc, 2, 0xDE60);
	PHY_WRITE(sc, 1, 0x0140);
	PHY_WRITE(sc, 0, 0x0077);
	val = (PHY_READ(sc, 4) & 0xFFF) | 0xA000;
	PHY_WRITE(sc, 4, val);
	PHY_WRITE(sc, 3, 0xDF01);
	PHY_WRITE(sc, 2, 0xDF20);
	PHY_WRITE(sc, 1, 0xFF95);
	PHY_WRITE(sc, 0, 0xFA00);
	val = (PHY_READ(sc, 4) & 0xFFF) | 0xB000;
	PHY_WRITE(sc, 4, val);
	PHY_WRITE(sc, 3, 0xFF41);
	PHY_WRITE(sc, 2, 0xDE20);
	PHY_WRITE(sc, 1, 0x0140);
	PHY_WRITE(sc, 0, 0x00BB);
	val = (PHY_READ(sc, 4) & 0xFFF) | 0xF000;
	PHY_WRITE(sc, 4, val);
	PHY_WRITE(sc, 3, 0xDF01);
	PHY_WRITE(sc, 2, 0xDF20);
	PHY_WRITE(sc, 1, 0xFF95);
	PHY_WRITE(sc, 0, 0xBF00);
	PHY_SETBIT(sc, 4, 0x0800);
	PHY_CLRBIT(sc, 4, 0x0800);
	PHY_WRITE(sc, 31, 0x0000);

	DELAY(40);
}

static void
rgephy_reset(struct rl_softc *sc)
{
	mii_phy_reset(sc);
	DELAY(1000);
	rgephy_load_dspcode(sc);
}

/* from mii_physubr.c (header above) */
void
mii_phy_reset(struct rl_softc *sc)
{
	int reg, i;

	if (sc->mii_flags & MIIF_NOISOLATE)
		reg = BMCR_RESET;
	else
		reg = BMCR_RESET | BMCR_ISO;
	PHY_WRITE(sc, MII_BMCR, reg);

	/*
	 * It is best to allow a little time for the reset to settle
	 * in before we start polling the BMCR again.  Notably, the
	 * DP83840A manual states that there should be a 500us delay
	 * between asserting software reset and attempting MII serial
	 * operations.  Also, a DP83815 can get into a bad state on
	 * cable removal and reinsertion if we do not delay here.
	 */
	DELAY(500);

	/* Wait another 100ms for it to complete. */
	for (i = 0; i < 100; i++) {
		reg = PHY_READ(sc, MII_BMCR);
		if ((reg & BMCR_RESET) == 0)
			break;
		DELAY(1000);
	}
}
