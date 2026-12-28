/*
 * A card whose slot lost its power for a moment (src/mlme/card_back.h): the configuration is written back whole, with bus
 * mastering off, before the start; and never for another card, a card that is gone, one that macOS moved, or one that has it.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "kit.h"
#include "../../src/mlme/card_back.h"
#include "power_gone.h"
static IOPCIDevice pci;
#define NEED(c, ...) KIT_CHECK(c, __VA_ARGS__)
static bool whole(const uint8_t *was) { return !memcmp(was + 0x10, pci.cfg + 0x10, 256 - 0x10) && (pci.configRead16(4) & 6) == 2; }

int main()
{
	kitQuiet = true;
	for (int io = 0; io < 2; io++) {
		uint8_t was[256], empty[256];
		pci.configWrite32(0, io ? 0x885210ec : 0x272514c3); pci.configWrite32(0x2c, 0x12345678);
		cfgCard(&pci, io); memcpy(was, pci.cfg, 256);
		cfgEmpty(&pci); memcpy(empty, pci.cfg, 256);
		{
			CardBack b;
			NEED(!b.restore(&pci) && !memcmp(empty, pci.cfg, 256), "written back though nothing was kept");
			b.keep(&pci);
			NEED(!b.restore(&pci) && !memcmp(empty, pci.cfg, 256), "an empty configuration was kept");
		}
		CardBack b;
		int seen = 1;                           /* every time the card is started: with its configuration */
		memcpy(pci.cfg, was, 256);
		NEED(b.start(&pci, [&] { seen &= whole(was); return 0; }) == 0 && seen == 1, "the first start");
		NEED(!b.restore(&pci) && !memcmp(was, pci.cfg, 256), "written to a card that has its configuration");
		memcpy(pci.cfg, empty, 256);
		NEED(b.start(&pci, [&] { seen &= whole(was); return -5; }) == -5 && seen == 1, "not written back before the start (io %d)", io);
		/* a start that failed keeps nothing new, and the next one still has the old copy */
		memcpy(pci.cfg, empty, 256);
		NEED(b.start(&pci, [&] { seen &= whole(was); return 0; }) == 0 && seen == 1, "only once");
		memcpy(pci.cfg, empty, 256); pci.configWrite32(0, 0x816810ec);
		NEED(!b.restore(&pci) && pci.configRead32(0x10) == (io ? 1u : 4u), "written to another card");
		memset(pci.cfg, 0xff, 256);
		NEED(!b.restore(&pci) && pci.cfg[4] == 0xff, "written though no card answers");
		memcpy(pci.cfg, empty, 256); pci.place.at = 0xf1000000;
		NEED(!b.restore(&pci) && !memcmp(empty, pci.cfg, 256), "the old address, and macOS has moved the card");
		/* macOS moved it and a start went well there: the new address counts */
		cfgCard(&pci, io); pci.configWrite32(io ? 0x18 : 0x10, 0xf1000004); memcpy(was, pci.cfg, 256);
		NEED(b.start(&pci, [] { return 0; }) == 0, "a start");
		cfgEmpty(&pci);
		NEED(b.restore(&pci) && whole(was), "not the new address");
		/* the driver is unloaded; the next one has only what hangs on the device */
		NEED(!CardBack::found(&pci) && !memcmp(was, pci.cfg, 256), "found: written to a card that has its configuration");
		cfgEmpty(&pci); memcpy(empty, pci.cfg, 256);
		NEED(CardBack::found(&pci) && whole(was), "unloaded while the power was gone: the next driver finds no configuration");
		memcpy(pci.cfg, empty, 256); pci.place.at = 0xf0000000;
		NEED(!CardBack::found(&pci) && !memcmp(empty, pci.cfg, 256), "found: the old address, and macOS has moved the card");
		pci.place.at = 0xf1000000; pci.configWrite32(0, 0x816810ec);
		NEED(!CardBack::found(&pci), "found: written to another card");
		pci.configWrite32(0, io ? 0x885210ec : 0x272514c3);
		{
			CardBack b; b.keep(&pci);
			memcpy(pci.cfg, empty, 256);
			NEED(!CardBack::found(&pci), "a start without addresses left the old copy on the device");
		}
		uint8_t old[8] = { 1 }; pci.setProperty("AnathemaWiFi-configuration", old, sizeof old);
		NEED(!CardBack::found(&pci) && !memcmp(empty, pci.cfg, 256), "found: another version's copy was taken");
		pci.removeProperty("AnathemaWiFi-configuration");
		NEED(!CardBack::found(&pci), "found: nothing was kept");
		pci.place.at = 0xf0000000;
	}
	puts("test_card_back: ok");
	return 0;
}
