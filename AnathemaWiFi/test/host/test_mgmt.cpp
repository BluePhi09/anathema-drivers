/*
 * Management frames anybody can write in the access point's name (host test, the driver's own source on kit.h): answers
 * nobody waits for must not reach a join, and deauthentications without end must not fill the log.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "../../src/iwl/IwlBackend.cpp"
#include "fake_card.h"

static int bad;
static const char *card;
#define T(c, what) do { if (!(c)) { bad++; printf("FAIL %s: %s\n", card, what); } } while (0)

struct Air {
	static Air *it;
	FakeClient cl;
	IwlBackend *b;
	bool forge = false, answers = false;            /* somebody else's answers before the access point's */
	uint16_t seen = 0;
	bool busy = false;

	explicit Air(const FakeCard &c)
	{
		IOPCIDevice *pci = fakePci(c);
		it = this;
		b = (IwlBackend *)anxwifi_intel_create((IOService *)pci, (OSObject *)pci, &cl);
		KIT_CHECK(b, "no backend: %s", kitLastLog);
		kitOnSleep = [] { it->tick(); };
		memcpy(b->mac, "\x02\x11\x22\x33\x44\x55", 6);
		memcpy(b->cur.r.bssid, "\x0a\xaa\xaa\xaa\xaa\xaa", 6);
		b->up = true;
		b->transInit();                         /* the rings; there is no firmware to answer */
	}
	~Air() { kitOnSleep = nullptr; b->ctlRunning = false; delete b; }

	/* a management frame from the access point's address, exactly as long as it is */
	void mgmt(uint8_t sub, const uint8_t *body, uint32_t n)
	{
		uint8_t *f = (uint8_t *)calloc(1, 24 + n);
		f[0] = sub;
		memcpy(f + 4, b->mac, 6); memcpy(f + 10, b->cur.r.bssid, 6); memcpy(f + 16, b->cur.r.bssid, 6);
		memcpy(f + 24, body, n);
		b->wl->closeGate(); b->handleMgmt(f, 24 + n, -50, 6); b->wl->openGate();
		free(f);
	}
	void authAnswer() { mgmt(0xb0, (const uint8_t *)"\0\0\2\0\0\0", 6); }
	void assocAnswer(uint8_t status, uint8_t aid) { const uint8_t a[6] = { 0x11, 0, status, 0, aid, 0xc0 }; mgmt(0x10, a, 6); }

	/* the driver waits: the firmware answers its command, the access point its last frame */
	void tick()
	{
		if (busy)
			return;
		busy = true;
		if (b->cmdWaiting && !b->fwDead) {
			const uint8_t *c = b->cmdBuf.va + (size_t)((b->cmdWrite - 1) & (b->cmdQueueSize - 1)) * kCmdBufSize;
			uint8_t a[16] = { c[0], c[1], c[2], c[3] };
			uint32_t n = 8;
			if (WIDE_ID(c[1], c[0]) == WIDE_ID(LONG_GROUP, ADD_STA)) a[4] = 1;
			if (WIDE_ID(c[1], c[0]) == WIDE_ID(DATA_PATH_GROUP, SCD_QUEUE_CONFIG_CMD)) { a[4] = 1; a[6] = 1; n = 12; }
			if (c[0] == TXPATH_FLUSH)       /* thrown away and reported, as the firmware does */
				b->dataRead = b->dataWrite & (kDataQueueSize - 1);
			b->wl->closeGate(); b->handlePacket(a, n); b->wl->openGate();
		} else if (answers && b->dataWrite && b->dataWrite != seen) {
			const uint8_t *q = b->dataBuf.va + (size_t)((b->dataWrite - 1) & (kDataQueueSize - 1)) * kTxBufSize + 4 +
			    (b->gen3 ? sizeof(iwl_tx_cmd_gen3) : sizeof(iwl_tx_cmd_gen2));
			seen = b->dataWrite;
			if (q[0] == 0xb0) {
				if (forge) assocAnswer(1, 9);
				authAnswer();
				if (forge) assocAnswer(1, 9);
			} else if (q[0] == 0x00) {
				if (forge) mgmt(0xb0, (const uint8_t *)"\0\0\2\0\1\0", 6);
				assocAnswer(0, 5);
				if (forge) assocAnswer(1, 9);
			}
		}
		busy = false;
	}

	int join()
	{
		Bss &s = b->bss[0];
		memset(&s, 0, sizeof s);
		s.valid = true;
		memcpy(s.r.bssid, "\x0a\xaa\xaa\xaa\xaa\xaa", 6);
		memcpy(s.r.ssid, "open", 4); s.r.ssidLen = 4;
		s.r.channel = 6; s.r.rssi = -50; s.r.security = kWiFiSecOpen; s.r.beaconInterval = 100;
		s.seenAt = nowMs();
		WiFiJoinParams p;
		memset(&p, 0, sizeof p);
		memcpy(p.ssid, "open", 4); p.ssidLen = 4; p.security = kWiFiSecOpen;
		answers = true;
		seen = 0;
		return b->doJoin(p);
	}
};
Air *Air::it;

static void joins(const FakeCard &c, bool forge)
{
	Air a(c);
	a.forge = forge;
	/* the link before this one had all but lost its packet numbers: that must not cost the new one anything */
	memset(a.b->row.row, ANX_ROW, sizeof a.b->row.row);
	a.b->row.seconds = ANX_ROW_SECONDS - 1;
	int r = a.join();
	T(!anx_replay_row_second(&a.b->row) && !a.b->row.seconds, "a new link starts with the refused frames of the old one");
	if (r) printf("%s: doJoin %d, last line: %s", c.name, r, kitLastLog);
	T(r == kWiFiOK && a.b->linkState == kLinkUp, forge ? "a join among forged answers" : "an ordinary join");
	T(a.b->aid == 5, "the access point's association answer counts");
	a.b->doDisconnect(3, false);
	a.assocAnswer(0, 7);
	T(!a.b->assocDone, "an association answer after leaving was taken");
	T(a.join() == kWiFiOK, "the next join");
}

/* how many of N deauthentications say something in the log */
static unsigned lines(Air &a, int n)
{
	unsigned k = 0;
	for (int i = 0; i < n; i++) {
		kitLastLog[0] = 0;
		a.mgmt(i & 1 ? 0xc0 : 0xa0, (const uint8_t *)"\3\0", 2);
		k += kitLastLog[0] != 0;
	}
	return k;
}

static void deauth(const FakeCard &c)
{
	Air a(c);
	T(lines(a, 1000) == 0, "deauthentications fill the log without a network joined");
	T(!(a.b->events & EV_DEAUTH), "a deauthentication without a network joined was taken");
	T(a.join() == kWiFiOK, "join");
	T(lines(a, 1000) == 1, "one line until the driver has left");
	T((a.b->events & EV_DEAUTH) && a.b->deauthReason == 3, "a deauthentication from the network we are in counts");
	a.b->doDisconnect(a.b->deauthReason, false);
	T(lines(a, 1000) == 0, "deauthentications fill the log after leaving");
	T(a.join() == kWiFiOK && lines(a, 1) == 1, "the first one of the next network counts again");
}

/* the 8000 family is off until it is asked for: nothing of the card is touched */
static void untried()
{
	static const uint16_t ids[] = { 0x24fd, 0x24f3, 0x24f4, 0x24f5, 0x24f6 };
	card = "8265";
	for (uint16_t id : ids) {
		IOPCIDevice *pci = fakePci({ "8265", id, 0x230, 0 });
		FakeClient cl;
		static uint8_t before[0x4000];
		memcpy(before, kitRegs, sizeof before);
		kitBootArgs = "";
		T(!anxwifi_intel_create((IOService *)pci, (OSObject *)pci, &cl) && strstr(kitLastLog, "anxwifi_8000=1"),
		    "attached without the boot-arg");
		T(!memcmp(before, kitRegs, sizeof before), "a register was written");
		kitBootArgs = "anxwifi_8000=1";
		pci->release();
	}
}

int main()
{
	untried();
	for (auto &c : kCards) {
		if (c.device == 0x2526) continue;       /* its commands go another way; the frames take the same */
		card = c.name;
		joins(c, false); joins(c, true); deauth(c);
	}
	printf("test_mgmt: %s\n", bad ? "FAILED" : "ok");
	return bad != 0;
}
