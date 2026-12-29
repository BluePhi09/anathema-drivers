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
#include <time.h>
#include <unistd.h>
using namespace anxwifi;

struct Gate : WiFiBackend {
	std::atomic<bool> changing{false}, stop{false}, napped{false};
	std::atomic<unsigned long> sent{0}, wrong{0}, busy{0}, late{0};
	int tx(const void *, size_t) override
	{
		for (int i = 0; i < 40; i++) {
			if (changing) { wrong++; break; }
			__builtin_ia32_pause();
		}
		if (sent >= 5000 && !napped.exchange(true)) usleep(300000);	/* as on a busy PC: no processor, in the middle of it */
		sent++;
		return 0;
	}
	void sender()
	{
		uint8_t f[64] = {};
		while (!stop) {
			if (send(f, sizeof f) == kWiFiErrBusy) busy++;
		}
	}
	void changer(int n)
	{
		for (int i = 0; i < n; i++) {
			txOpen(kGateKeyed);
			time_t t = time(NULL);
			for (unsigned long s = sent; sent < s + 20;) {
				if (time(NULL) - t > 60) { printf("FAIL an open gate lets nothing through\n"); late++; return; }
				sched_yield();
			}
			/* it ends as soon as the last sender is out. A sender may get no processor for long: half a minute in all, not txStop()'s thousand short sleeps */
			int k = 0;
			if (!txStop(kGateHeld, [&k] { usleep(k++ < 500 ? 50 : 60000); })) { late++; return; }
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
	if (g.send(f, sizeof f) != kWiFiErrNotUp) { printf("FAIL a gate nobody opened lets frames through\n"); return 1; }
	std::thread a([&] { g.sender(); }), b([&] { g.sender(); }), c([&] { g.sender(); });
	g.changer(5000);
	g.stop = true;
	a.join(); b.join(); c.join();
	printf("test_gate: %lu frames, %lu held back, %lu at the wrong moment, %lu waits in vain\n", g.sent.load(), g.busy.load(), g.wrong.load(), g.late.load());
	if (g.wrong || g.late || !g.busy) { printf("FAIL the gate\n"); return 1; }
	printf("test_gate: ok\n");
	return 0;
}
