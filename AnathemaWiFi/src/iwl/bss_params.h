/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Copyright (C) 2012-2014, 2018-2025 Intel Corporation
 *
 * What an access point's beacon (or probe response) asks of its clients, for the firmware's MAC or link context. Plain C,
 * no allocation: the kext and test/test_bss_params.c build the same file. The response rates follow iwl_mvm_ack_rates
 * of Linux 7.3.8 drivers/net/wireless/intel/iwlwifi/mvm/mac-ctxt.c (GPL-2.0 OR BSD-3-Clause, used under BSD-3-Clause;
 * the terms are in iwl_api.h).
 */
#ifndef ANX_BSS_PARAMS_H
#define ANX_BSS_PARAMS_H
#include <stdint.h>
#include <stddef.h>

struct anx_bss_params {
	uint8_t ackCck;         /* rates for our acknowledgements: bit 0..3 = 1, 2, 5.5, 11 Mb/s */
	uint8_t ackOfdm;        /* bit 0..7 = 6, 9, 12, 18, 24, 36, 48, 54 Mb/s */
	uint8_t lowestBasic;    /* the lowest basic rate, in 500 kb/s (2 = 1 Mb/s): what any station of the network hears */
	uint8_t erpProtect;     /* 802.11b stations about: CTS-to-self before OFDM frames */
	uint8_t shortSlot;      /* 9 us slots (always on 5 GHz) */
	uint8_t shortPreamble;  /* allowed on CCK rates */
	uint8_t dtimPeriod;     /* beacons per DTIM, at least 1 */
	uint8_t dtimCount;      /* beacons until the next one */
	uint8_t hasTim;
	uint8_t csa;            /* a channel switch is announced */
	uint8_t csaQuiet;       /* ... and nobody may transmit until it is done */
	uint8_t csaChannel, csaCount;
};

#ifdef __cplusplus
extern "C" {
#endif
/* from the elements, the capability field and the channel the access point is on */
void anx_bss_params_parse(struct anx_bss_params *p, const uint8_t *ies, size_t len, uint16_t capability,
    uint8_t channel);
/* whether the firmware has to be told: something other than the DTIM count differs */
int anx_bss_params_differ(const struct anx_bss_params *a, const struct anx_bss_params *b);
#ifdef __cplusplus
}
#endif
#endif
