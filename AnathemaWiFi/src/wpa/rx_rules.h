/*
 * What a station takes from its access point once the keys are set: everything else must have been decrypted.
 * Plain C, so the kext and the host test build the same file.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef ANX_RX_RULES_H
#define ANX_RX_RULES_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>

/* an unencrypted Ethernet frame while the port is protected: only a key agreement message (EAPOL; it has its own
 * integrity check) for this station or the 802.1X group address, never one for anybody else or everybody */
static inline int anx_rx_clear_ok(const uint8_t *eth, size_t len, const uint8_t own[6])
{
	static const uint8_t pae[6] = { 0x01, 0x80, 0xc2, 0x00, 0x00, 0x03 };
	return len > 14 && eth[12] == 0x88 && eth[13] == 0x8e && (!memcmp(eth, own, 6) || !memcmp(eth, pae, 6));
}

#endif
