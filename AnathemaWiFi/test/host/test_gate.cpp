/*
 * WiFiBackend::send() and txStop() (include/wifi_backend.h) with real threads: once txStop() has said yes, nobody is in tx(),
 * and nobody comes in until the gate opens again.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "../../include/wifi_backend.h"
#include <atomic>
#include <stdio.h>
#include <thread>
#include <unistd.h>
using namespace anxwifi;

struct Gate : WiFiBackend {
	std::atomic<bool> changing{false}, stop{false};
	std::atomic<unsigned long> sent{0}, wrong{0}, busy{0}, late{0};
	std::atomic<unsigned long> turns[3] = {};
	int tx(const void *, size_t) override
	{
		for (int i = 0; i < 40; i++) {
			if (changing) { wrong++; break; }
			__builtin_ia32_pause();
		}
		sent++;
		return 0;
	}
	void sender(int n)
	{
		uint8_t f[64] = {};
		while (!stop) {
			if (send(f, sizeof f) == kWiFiErrBusy) busy++;
			turns[n]++;
		}
	}
	/* a pause until every sender has come back from a frame. By the clock alone a full machine that leaves a sender in the
	   middle of its frame for 0.1 s looks like a gate that never empties. */
	void turn()
	{
		unsigned long was[3];
		for (int i = 0; i < 3; i++) was[i] = turns[i];
		for (int i = 0; i < 3; i++) while (turns[i] == was[i]) usleep(50);
	}
	void changer(int n)
	{
		for (int i = 0; i < n; i++) {
			txOpen(kGateKeyed);
			for (unsigned long s = sent; sent < s + 20;) sched_yield();
			if (!txStop(kGateHeld, [] { usleep(50); }) && !txStop(kGateHeld, [this] { turn(); })) { late++; return; }
			changing = true;
			for (int j = 0; j < 200; j++) __builtin_ia32_pause();
			changing = false;
		}
	}
	int powerOn() override { return 0; }
	void powerOff() override {}
	bool isPoweredOn() const override { return true; }
	void getCapabilities(WiFiCapabilities *) const override {}
	int startScan(const WiFiScanRequest &) override { return 0; }
	int abortScan() override { return 0; }
	int join(const WiFiJoinParams &) override { return 0; }
	int disconnect(uint16_t) override { return 0; }
	int setKey(const WiFiKey &) override { return 0; }
	void getLinkInfo(WiFiLinkInfo *) const override {}
	void getStats(WiFiStats *) const override {}
};

int main()
{
	Gate g;
	uint8_t f[64] = {};
	if (g.send(f, sizeof f) != kWiFiErrNotUp) { printf("a gate nobody opened lets frames through\n"); return 1; }
	std::thread a([&] { g.sender(0); }), b([&] { g.sender(1); }), c([&] { g.sender(2); });
	g.changer(5000);
	g.stop = true;
	a.join(); b.join(); c.join();
	printf("test_gate: %lu frames, %lu held back, %lu at the wrong moment, %lu waits in vain\n", g.sent.load(), g.busy.load(), g.wrong.load(), g.late.load());
	if (g.wrong || g.late || !g.busy) return 1;
	printf("test_gate: ok\n");
	return 0;
}
