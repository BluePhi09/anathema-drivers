/*
 * The station address macOS asks for, on its way to the card. macOS gives each network an address of its own and goes
 * back to the card's; a card takes one only while it neither scans nor holds a link. So the wish is kept, and given
 * to the card before the next scan or join. A join must not start with another address than macOS uses: no answer
 * would reach it, and the network would see an address that macOS keeps from it.
 * Plain C++ without the kernel, so that test/test_station_mac.cpp runs it on the host. Work loop only: no lock.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef ANX_STATION_MAC_H
#define ANX_STATION_MAC_H

#include <stdint.h>
#include <string.h>

struct AnxStationMac {
	uint8_t own[6] = {}, want[6] = {}, has[6] = {};

	void begin(const uint8_t *m) { memcpy(own, m, 6); memcpy(want, m, 6); memcpy(has, m, 6); }
	bool waits() const { return memcmp(want, has, 6) != 0; }
	/* 0: the card has the address macOS wants. Else the backend's error; the wish stays */
	template <class Backend> int give(Backend *be)
	{
		static const uint8_t zero[6] = {};      /* the card's own, for the backend */
		if (!waits())
			return 0;
		int r = be->setMacAddress(memcmp(want, own, 6) ? want : zero);
		if (!r)
			memcpy(has, want, 6);
		return r;
	}
	template <class Backend> int ask(Backend *be, const uint8_t *m)
	{
		memcpy(want, m, 6);
		return give(be);
	}
	void refused() { memcpy(want, has, 6); }        /* the card can't: macOS is told so */
};

#endif
