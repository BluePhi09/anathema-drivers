/* power_gone.h: each driver's own powerOn() behind a slot that lost its power (src/mlme/card_back.h).
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause */
#pragma once
static void cfgCard(IOPCIDevice *p, bool io)            /* as macOS sets a card up; IO: the first window is an I/O one, as Realtek's */
{
	p->configWrite16(kIOPCIConfigCommand, 0x402);
	for (int r = 0x10; r < 0x28; r += 4) p->configWrite32(r, 0);
	if (io) p->configWrite32(0x10, 0xe001);
	p->configWrite32(io ? 0x18 : 0x10, 0xf0000004);
	p->cfg[0x34] = 0x50; p->cfg[0x50] = kIOPCIMSICapability; p->cfg[0x51] = 0x70;
	p->configWrite16(0x52, 0x81); p->configWrite32(0x54, 0xfee00000); p->configWrite32(0x58, 0); p->configWrite16(0x5c, 0x4071);
	p->cfg[0x70] = kIOPCIPCIExpressCapability; p->cfg[0x71] = 0; p->configWrite16(0x72, 2);
	p->configWrite16(0x78, 0x2810); p->configWrite16(0x80, 0x40); p->configWrite16(0x98, 0x400);
}
static void cfgEmpty(IOPCIDevice *p)                    /* the power was gone: what the card is stays, what it was told is lost */
{
	p->configWrite16(kIOPCIConfigCommand, 0);
	for (int r = 0x10; r < 0x28; r += 4) p->configWrite32(r, p->configRead32(r) & 0xf);
	p->configWrite16(0x52, 0x80); p->configWrite32(0x54, 0); p->configWrite16(0x5c, 0);
	p->configWrite16(0x78, 0x2010); p->configWrite16(0x80, 0); p->configWrite16(0x98, 0);
}
template <class B> static bool powerGone(B *b, IOPCIDevice *p)
{
	uint8_t before[256], was[256]; memcpy(was, p->cfg, sizeof was);
	cfgCard(p, false); memcpy(before, p->cfg, sizeof before);
	b->back.keep(p);                                /* as after a start that went well */
	cfgEmpty(p);
	(void)b->powerOn();
	bool back = !memcmp(before + 0x10, p->cfg + 0x10, 256 - 0x10) && (p->cfg[kIOPCIConfigCommand] & 2);
	uint8_t command = p->cfg[kIOPCIConfigCommand] & 4;
	memcpy(p->cfg, was, sizeof was);
	p->cfg[kIOPCIConfigCommand] = (p->cfg[kIOPCIConfigCommand] & ~4) | command;
	return back;
}
