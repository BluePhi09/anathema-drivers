/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Copyright (C) 2012-2014, 2018-2025 Intel Corporation
 *
 * Reads an access point's elements; see bss_params.h for the source and the licence.
 */
#include "bss_params.h"

enum { EL_RATES = 1, EL_TIM = 5, EL_CSA = 37, EL_ERP = 42, EL_XRATES = 50, EL_ECSA = 60 };
enum { CAP_SHORT_PREAMBLE = 0x0020, CAP_SHORT_SLOT = 0x0400 };
enum { ERP_USE_PROTECTION = 0x02, ERP_BARKER_PREAMBLE = 0x04 };

static const uint8_t cck[4] = { 2, 4, 11, 22 };
static const uint8_t ofdm[8] = { 12, 18, 24, 36, 48, 72, 96, 108 };

void anx_bss_params_parse(struct anx_bss_params *p, const uint8_t *ies, size_t len, uint16_t capability,
    uint8_t channel)
{
	const int g24 = channel <= 14;
	uint8_t bc = 0, bo = 0, low = 0xff, barker = 0;
	int i;

	for (size_t k = 0; k < sizeof *p; k++)
		((uint8_t *)p)[k] = 0;
	p->dtimPeriod = 1;
	for (size_t o = 0; o + 2 <= len && o + 2 + ies[o + 1] <= len; o += 2 + ies[o + 1]) {
		const uint8_t *e = ies + o + 2;
		uint8_t n = ies[o + 1];

		switch (ies[o]) {
		case EL_RATES:
		case EL_XRATES:
			for (uint8_t k = 0; k < n; k++) {
				uint8_t r = e[k] & 0x7f;
				int known = 0;
				if (!(e[k] & 0x80))
					continue;               /* supported, not basic */
				for (i = 0; i < 4; i++)
					if (r == cck[i]) { bc |= 1u << i; known = 1; }
				for (i = 0; i < 8; i++)
					if (r == ofdm[i]) { bo |= 1u << i; known = 1; }
				if (known && r < low)           /* not a BSS membership selector */
					low = r;
			}
			break;
		case EL_TIM:
			if (n >= 2) {
				p->hasTim = 1;
				p->dtimCount = e[0];
				p->dtimPeriod = e[1] ? e[1] : 1;
			}
			break;
		case EL_ERP:
			if (n >= 1 && g24) {
				p->erpProtect = (e[0] & ERP_USE_PROTECTION) != 0;
				barker = (e[0] & ERP_BARKER_PREAMBLE) != 0;
			}
			break;
		case EL_CSA:
			if (n >= 3) {
				p->csa = 1; p->csaQuiet = e[0] == 1; p->csaChannel = e[1]; p->csaCount = e[2];
			}
			break;
		case EL_ECSA:
			if (n >= 4 && !p->csa) {
				p->csa = 1; p->csaQuiet = e[0] == 1; p->csaChannel = e[2]; p->csaCount = e[3];
			}
			break;
		}
	}
	p->lowestBasic = low != 0xff ? low : g24 ? 2 : 12;
	p->shortSlot = !g24 || (capability & CAP_SHORT_SLOT);
	p->shortPreamble = g24 && (capability & CAP_SHORT_PREAMBLE) && !barker;

	/* a response goes out at the highest basic rate not above the rate of what it answers, else at the highest
	 * mandatory one (IEEE 802.11-2007 9.6): so the basic rates, and the mandatory ones below all of them */
	p->ackOfdm = bo;
	if (!(bo & 0x1f)) p->ackOfdm |= 0x10;           /* 24 */
	if (!(bo & 0x07)) p->ackOfdm |= 0x04;           /* 12 */
	p->ackOfdm |= 0x01;                             /* 6 */
	if (g24) {
		p->ackCck = bc;
		for (i = 3; i >= 0; i--)
			if (!(bc & ((2u << i) - 1)))
				p->ackCck |= 1u << i;
		p->ackCck |= 0x01;
	}
}

int anx_bss_params_differ(const struct anx_bss_params *a, const struct anx_bss_params *b)
{
	return a->ackCck != b->ackCck || a->ackOfdm != b->ackOfdm || a->erpProtect != b->erpProtect ||
	    a->shortSlot != b->shortSlot || a->shortPreamble != b->shortPreamble || a->dtimPeriod != b->dtimPeriod;
}
