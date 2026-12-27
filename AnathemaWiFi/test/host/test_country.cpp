/*
 * The firmware's answer to "you are in this country", on every generation of Intel card: with a wrong one (more channels than
 * arrived, none, cut short, no answer) the card goes back to the channels of its own memory, says so in one line and goes on.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "../../src/iwl/IwlBackend.cpp"
#include "fake_card.h"

static IwlBackend *b;
static uint8_t answer[600];
static uint32_t answerLen;

int main()
{
	kitQuiet = true;
	/* head: how much stands before the channels; the 9000 family's answer is the shortest */
	struct { FakeCard card; uint32_t head; } all[] = {
		{ { "9260", 0x2526, 0x321, 0x105110 }, 16 }, { { "AX200", 0x2723, 0x340, 0x10a100 }, 20 }, { { "AX210", 0x2725, 0x420, 0x10d000 }, 20 } };
	for (auto &x : all) {
		FakeClient cl;
		auto *pci = fakePci(x.card);
		b = (IwlBackend *)anxwifi_intel_create((IOService *)pci, pci, &cl);
		KIT_CHECK(b, "%s: not taken: %s", x.card.name, kitLastLog);
		KIT_CHECK(b->allocRings(), "%s: rings", x.card.name);
		uint32_t nvm[51];
		for (int i = 0; i < 51; i++) nvm[i] = i < 11;
		b->skuFlags = 0; b->setChannelMap(nvm, 51); b->keepChannelMap();
		kitOnSleep = [] { memcpy(b->cmdResp, answer, answerLen); b->cmdRespLen = answerLen; b->events |= EV_CMD_DONE; };
		auto ask = [&](uint32_t claims, uint32_t there, int cut) {
			memset(answer, 0, sizeof answer);
			memcpy(answer + x.head - 4, &claims, 4);
			for (uint32_t i = 0; i < there; i++) answer[x.head + 4 * i] = 1;
			answerLen = x.head + 4 * there - cut;
			kitLogs = 0;
			return b->updateCountry('D' << 8 | 'E', 1);
		};
		struct { uint32_t claims, there; int cut; } wrong[] = { { 52, 51, 0 }, { 0xffffffff, 51, 0 }, { 0x40000033, 51, 0 }, { 51, 51, 1 }, { 0, 0, 0 }, { 0, 0, 5 }, { 1, 0, 0 } };
		for (auto &w : wrong) {
			KIT_CHECK(ask(51, 51, 0) == kWiFiOK && b->channelOk(36), "%s: a good answer: %s", x.card.name, kitLastLog);
			KIT_CHECK(ask(w.claims, w.there, w.cut) != kWiFiOK && kitLogs == 1, "%s: %u of %u channels: %d lines, %s", x.card.name, w.there, w.claims, kitLogs, kitLastLog);
			KIT_CHECK(b->channelOk(1) && b->channelOk(11) && !b->channelOk(12) && !b->channelOk(36), "%s: %u of %u channels: not the card's own", x.card.name, w.there, w.claims);
			KIT_CHECK(!b->fwDead, "%s: a wrong country stopped the card", x.card.name);
		}
		kitOnSleep = nullptr;
		b->quitting = true; b->ctlRunning = false; delete b;
		printf("test_country: %s ok\n", x.card.name);
	}
	return 0;
}
