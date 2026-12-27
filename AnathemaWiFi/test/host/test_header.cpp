/*
 * What goes out in the sequence control field of a frame (host test, the driver's own source on kit.h). Its low four bits
 * are the fragment number: an access point acknowledges a frame with anything but 0 there and never hands it on. Whatever
 * the caller's buffer holds in those two bytes must not reach the card.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "../../src/iwl/IwlBackend.cpp"
#include "fake_card.h"

int main()
{
	int bad = 0;
	for (const FakeCard &c : kCards) {
		FakeClient cl;
		IOPCIDevice *pci = fakePci(c);
		IwlBackend *b = (IwlBackend *)anxwifi_intel_create((IOService *)pci, (OSObject *)pci, &cl);
		KIT_CHECK(b, "no backend: %s", kitLastLog);
		KIT_CHECK(b->allocRings(), "no rings");
		b->dataQueue = 1;
		b->txClosed = false;
		static const uint32_t body[2] = {};
		for (int kind = 0; kind < 2; kind++) {          /* authentication, data */
			uint8_t hdr[24];
			memset(hdr, 0xa5, sizeof hdr);
			hdr[0] = kind ? 0x08 : 0xb0;
			uint32_t idx = b->dataWrite & 0xff;
			int r = b->sendFrame(hdr, sizeof hdr, (const uint8_t *)body, sizeof body, false, !kind, false);
			const uint8_t *f = b->dataBuf.va + (size_t)idx * kTxBufSize, *at = nullptr;
			for (uint32_t i = 4; i < 200 && !at; i++)       /* behind the command, whose length differs */
				if (!memcmp(f + i, hdr, 22))
					at = f + i;
			if (r != kWiFiOK || !at || (at[22] & 0x0f)) {
				printf("FAIL %s, %s: result %d, fragment number %d\n", c.name, kind ? "data" : "authentication", r,
				    at ? at[22] & 0x0f : -1);
				bad++;
			}
		}
		b->ctlRunning = false;          /* 0.2.0: nobody runs the control thread here, and the destructor waits for its end */
		delete b;
	}
	printf("test_header: %s\n", bad ? "FAILED" : "ok");
	return bad != 0;
}
