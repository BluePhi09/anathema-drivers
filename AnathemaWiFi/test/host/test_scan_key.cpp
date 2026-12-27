/*
 * A key message from the access point in the middle of a scan (host test, the driver's own source on kit.h). The access point repeats
 * it for some three seconds and then lets the client go; a scan of all channels takes longer. So the scan ends early, and the message
 * is still there for the control loop.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "../../src/iwl/IwlBackend.cpp"
#include "fake_card.h"

static int bad;
static IwlBackend *b;
static uint64_t scanEnds, keyAt;
static bool busy, aborted;

static void tick()
{
	if (busy)
		return;
	busy = true;
	if (keyAt && nowMs() >= keyAt) { keyAt = 0; b->events |= EV_EAPOL; }
	if (scanEnds && nowMs() >= scanEnds) { scanEnds = 0; b->events |= EV_SCAN_DONE; }
	if (b->cmdWaiting && !b->fwDead) {
		const uint8_t *c = b->cmdBuf.va + (size_t)((b->cmdWrite - 1) & (b->cmdQueueSize - 1)) * kCmdBufSize;
		uint8_t a[16] = { c[0], c[1], c[2], c[3] };
		if (WIDE_ID(c[1], c[0]) == WIDE_ID(LONG_GROUP, SCAN_ABORT_UMAC)) { aborted = true; scanEnds = nowMs(); }
		b->wl->closeGate(); b->handlePacket(a, 8); b->wl->openGate();
	}
	busy = false;
}

int main()
{
	kitQuiet = true;
	for (const FakeCard &card : kCards)
		for (int up = 0; up < 2; up++) {
			FakeClient cl;
			IOPCIDevice *pci = fakePci(card);
			b = (IwlBackend *)anxwifi_intel_create((IOService *)pci, (OSObject *)pci, &cl);
			KIT_CHECK(b, "no backend: %s", kitLastLog);
			memcpy(b->mac, "\x02\x11\x22\x33\x44\x55", 6);
			b->up = true;
			b->transInit();
			b->linkState = up ? kLinkUp : kLinkDown;
			b->keysSet = up;
			b->scanning = true;
			aborted = false;
			uint64_t t = nowMs();
			scanEnds = t + 4000; keyAt = t + 300;
			kitOnSleep = tick;
			int r = b->finishScan(t);
			t = nowMs() - t;
			kitOnSleep = nullptr;
			/* without a link such a message means nothing here, and the scan goes on */
			if (r || aborted != (up != 0) || (up ? t > 400 : t < 4000)) {
				bad++; printf("FAIL %s, link %s: the scan ended after %llu ms (%d)\n", card.name, up ? "up" : "down", (unsigned long long)t, r);
			}
			if (!(b->events & EV_EAPOL)) { bad++; printf("FAIL %s: the key message is forgotten\n", card.name); }
			b->ctlRunning = false; delete b;
		}
	printf(bad ? "%d FAILED\n" : "test_scan_key: ok\n", bad);
	return bad != 0;
}
