/*
 * This project's own "world" domain: the channels a card may use when nobody has told it the country, the lowest of the
 * public rules known here (each entry says which). One table for every backend whose vendor leaves this to the system:
 * ANX_WORLD_CHANNELS(FREE, LISTEN, RADAR) expands to one FREE/LISTEN/RADAR(channel, dBm EIRP) per 20 MHz channel.
 * LISTEN: no transmission before an access point was heard there; RADAR: the same, shared with radar.
 *
 * 2.4 GHz: 100 mW (ETSI EN 300 328). 12 and 13 are not allowed everywhere: listen first. 14 (Japan, 802.11b): never.
 * 5150-5350 and 5470-5725 MHz: 100 mW, what EN 301 893 leaves a device without transmit power control on 5250-5350;
 * 52-144 are shared with radar. 5725-5850: 25 mW, the European short-range limit (EN 300 440); 13 dBm is under it.
 * All of 5 GHz: listen first, some country forbids each part of it. 6 GHz: not at all, for now.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: ISC
 */
#ifndef ANX_WORLD_CHANNELS_H
#define ANX_WORLD_CHANNELS_H

#define ANX_WORLD_CHANNELS(F, P, R) \
	F(1, 20) F(2, 20) F(3, 20) F(4, 20) F(5, 20) F(6, 20) F(7, 20) F(8, 20) F(9, 20) F(10, 20) F(11, 20) \
	P(12, 20) P(13, 20) \
	P(36, 20) P(40, 20) P(44, 20) P(48, 20) R(52, 20) R(56, 20) R(60, 20) R(64, 20) \
	R(100, 20) R(104, 20) R(108, 20) R(112, 20) R(116, 20) R(120, 20) R(124, 20) R(128, 20) R(132, 20) R(136, 20) \
	R(140, 20) R(144, 20) \
	P(149, 13) P(153, 13) P(157, 13) P(161, 13) P(165, 13)

#endif
