/*
 * What test_8265.cpp and test_7260.cpp have in common: start, scan, join, frames both ways, WPA2 with its keys, the control
 * loop. Included behind their Card and T; CARD is what their Card is made of.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
static void wholeWay()
{
	what = "start, scan, join";
	Card c CARD;
	T(c.b, "no backend"); if (!c.b) return;
	int r = c.b->powerOn();
	T(r == kWiFiOK, "powerOn %d", r); if (r) { c.rules(); return; }
	T(!memcmp(c.b->mac, c.hw.mac, 6), "the address from the NVM");
	T(c.hw.alives == 2, "%d images alive", c.hw.alives);
	r = c.scan();
	T(r == kWiFiOK, "scan %d", r);
	bool two = false, five = false;
	for (auto &s : c.cl.seen) if (s.ssidLen == 8 && !memcmp(s.ssid, "anathema", 8)) {
		two |= s.channel == 6 && s.rssi == -45; five |= s.channel == 36 && s.rssi == -60; }
	T(two && five, "both access points with channel and signal (%zu results)", c.cl.seen.size());
	r = c.join();
	T(r == kWiFiOK && c.b->linkState == kLinkUp, "join %d, link %u", r, c.b->linkState);
	T(std::count(c.hw.cmdLog.begin(), c.hw.cmdLog.end(), (uint32_t)TIME_QUOTA_CMD) + std::count(c.hw.cmdLog.begin(), c.hw.cmdLog.end(), (uint32_t)(0x100 | TIME_QUOTA_CMD)), "no time quota");

	/* a frame out, more of them than the ring has places, and one in */
	std::vector<std::vector<uint8_t>> sent;
	c.hw.onFrame = [&](const uint8_t *f, uint32_t n) { if ((f[0] & 0x0c) == 8) sent.emplace_back(f, f + n); };
	uint8_t e[114]; memset(e, 0x42, sizeof e); memset(e, 0xff, 6); memcpy(e + 6, c.b->mac, 6); e[12] = 8; e[13] = 0;
	unsigned took = 0;
	for (int i = 0; i < 600; i++) { e[14] = (uint8_t)i; e[15] = (uint8_t)(i >> 8);
		int x = c.b->tx(e, sizeof e); if (x == kWiFiOK) took++; else c.idle(5); if (x) i--; if (kitNs > 400000000000ull) break; }
	c.idle(50);
	T(took == 600 && sent.size() == 600, "%u frames taken, %zu on the air", took, sent.size());
	bool order = true;
	for (size_t i = 0; i < sent.size(); i++) { auto &f = sent[i]; order &= f.size() > 40 && f[f.size() - 100] == (uint8_t)i && f[f.size() - 99] == (uint8_t)(i >> 8); }
	T(order, "in order and whole");
	uint8_t d[24 + 8 + 60] = { 0x08, 0x02 };
	memcpy(d + 4, c.b->mac, 6); memcpy(d + 10, c.b->cur.r.bssid, 6); memcpy(d + 16, "\x02\0\0\0\0\7", 6); d[22] = 0x10;
	memcpy(d + 24, "\xaa\xaa\3\0\0\0\x08\0", 8); memset(d + 32, 0x37, 60);
	c.hw.deliver(d, sizeof d, -50, c.b->cur.r.channel); c.idle(20);
	T(c.cl.rx.size() == 1 && c.cl.rx[0].size() == 74 && c.cl.rx[0][73] == 0x37 && c.cl.rx[0][12] == 8, "a data frame in (%zu)", c.cl.rx.size());
	c.hw.deliver(d, sizeof d, -50, 6, 2); c.idle(20);
	T(c.cl.rx.size() == 1, "a frame with a wrong checksum got through");
	/* the receive ring goes round several times */
	for (int i = 0; i < 1500; i++) { d[22] = (uint8_t)(i << 4); d[23] = (uint8_t)(i >> 4); c.hw.deliver(d, sizeof d, -50, 6); c.idle(1); }
	c.idle(50);
	T(c.cl.rx.size() == 1501, "%zu of 1500 frames in", c.cl.rx.size() - 1);
	c.b->powerOff();
	T(!c.b->isPoweredOn(), "off");
	r = c.b->powerOn();
	T(r == kWiFiOK && c.scan() == kWiFiOK && c.join() == kWiFiOK, "a second time (%d)", r);
	c.b->powerOff();
	for (uint32_t u : c.hw.unknown) printf("  the model doesn't know command 0x%x\n", u);
	c.rules();
}

/* ---- WPA2: the access point and the card's CCMP are fake_wpa2.h's and fake_8265.h's ---- */

#include "storm.h"
struct Locked : Card {
	std::string log; uint64_t bcnAt = 0;            /* what the driver said; the access point's next beacon */
	int eapol = 0;                                  /* handshake frames under the pairwise key */
	std::vector<std::vector<uint8_t>> plain, air;   /* data frames as the access point read them, and as they were sent */
	template <class... A> explicit Locked(A... a) : Card(a...)
	{
		for (auto &a : hw.aps) a.passphrase = "correct horse battery";
		kitOnLog = [](const char *l) { static_cast<Locked *>(it())->log += l; };
		hw.onPlain = [this](const uint8_t *f, uint32_t n) {    /* the handshake's own frames apart */
			size_t h = fw2::dataHdrLen(f);
			if (n >= h + 8 && f[h + 6] == 0x88 && f[h + 7] == 0x8e) eapol++; else plain.emplace_back(f, f + n); };
		hw.onFrame = [this](const uint8_t *f, uint32_t n) { if ((f[0] & 0x0c) == 8) air.emplace_back(f, f + n); };
	}
	~Locked() { kitOnLog = nullptr; }
	bool on() { return b && !b->powerOn() && !scan(); }
	int join2(const char *pass = "correct horse battery")
	{
		WiFiJoinParams p; memset(&p, 0, sizeof p);
		memcpy(p.ssid, "anathema", 8); p.ssidLen = 8; p.security = kWiFiSecWPA2PSK; strcpy(p.passphrase, pass);
		return b->doJoin(p);
	}
	/* the driver's own control loop, for so long, and then it is told to stop; what it gave to the firmware or answered in
	 * that time is its own doing */
	static uint64_t &until() { static uint64_t t; return t; }
	void serve(int ms)
	{
		static void (*was)(); was = kitOnSleep; until() = kitNs + ms * 1000000ull;
		kitOnSleep = [] {
			auto *c = static_cast<Locked *>(it());
			if (c->hw.wpaAp && kitNs >= c->bcnAt) { c->bcnAt = kitNs + 102400000; c->hw.beacon(*c->hw.wpaAp, false); }
			was(); if (kitNs >= until()) { auto *b = it()->b; b->quitting = true; b->events |= EV_QUIT; }
		};
		b->ctlLoop();
		kitOnSleep = was; b->quitting = false; b->events &= ~EV_QUIT;
	}
	/* one frame to the access point: true if it read exactly what was sent */
	bool out(uint8_t mark)
	{
		uint8_t e[114]; memset(e, mark, sizeof e); memset(e, 0xff, 6); memcpy(e + 6, b->mac, 6); e[12] = 8; e[13] = 0;
		size_t was = plain.size();
		if (b->tx(e, sizeof e)) return false;
		serve(20);
		if (plain.size() != was + 1) return false;
		auto &f = plain.back();
		return f.size() > 100 && !memcmp(f.data() + f.size() - 100, e + 14, 100);
	}
	/* one frame from it: how many the front end got, each looked at */
	int in(uint8_t mark, bool group = false, Fake8265::ApTx how = Fake8265::Good)
	{
		uint8_t d[60]; memset(d, mark, sizeof d);
		size_t was = cl.rx.size();
		T(hw.apSend(0x0800, d, sizeof d, group, how), "the access point has no key");
		serve(10);
		for (size_t i = was; i < cl.rx.size(); i++) {
			auto &f = cl.rx[i]; size_t mic = hw.rxKeepMic ? 8 : 0;  /* the MIC stays behind the packet, which names its own length */
			T((f.size() == 74 || f.size() == 74 + mic) && f[12] == 8 && f[13] == 0 && !memcmp(f.data() + 14, d, 60) && !memcmp(f.data(), group ? (const uint8_t *)"\377\377\377\377\377\377" : b->mac, 6),
				"frame 0x%x came as %zu other bytes", mark, f.size());
		}
		return (int)(cl.rx.size() - was);
	}
	void bothWays(uint8_t m) { T(out(m), "0x%x: not out", m); T(in(m) == 1, "0x%x: not in", m); T(in(m, true) == 1, "0x%x: broadcast not in", m); }
};

/* no interrupt ever arrives (messages lost): slower, but the card starts, scans and joins */
static void noMessages()
{
	what = "every interrupt lost";
	Card c CARD; if (!c.b) { T(false, "no backend"); return; }
	c.deaf = true;
	int r = c.b->powerOn();
	T(r == kWiFiOK, "powerOn %d", r); if (r) return;
	r = c.scan(); T(r == kWiFiOK, "scan %d", r);
	r = c.join(); T(r == kWiFiOK && c.b->linkState == kLinkUp, "join %d", r);
	c.rules();
}

/* the 7000 family is told "associated" together with the time of a beacon; an access point without any is joined all the same */
static void beaconFirst(bool any)
{
	what = any ? "the first beacon comes after the association" : "no beacon ever comes";
	Locked c CARD; if (!c.on()) { T(false, "no start"); return; }
	static void (*was)(); was = kitOnSleep; static bool beacons; beacons = any; c.bcnAt = 0;
	kitOnSleep = [] {
		auto *c = static_cast<Locked *>(Card::it());
		if (beacons && c->hw.wpaAp) { if (!c->bcnAt) c->bcnAt = kitNs + 90000000; else if (kitNs >= c->bcnAt) { c->bcnAt = kitNs + 102400000; c->hw.beacon(*c->hw.wpaAp, false); } }
		was(); };
	int r = c.join2(); kitOnSleep = was;
	T(r == kWiFiOK && c.b->linkState == kLinkUp, "join %d", r);
	T(c.hw.macAssocs > 0, "the card never heard \"associated\"");
	T(any ? c.hw.noClock == 0 : c.hw.noClock > 0, "%d of %d without a beacon's time", c.hw.noClock, c.hw.macAssocs);
	c.rules();
}
static void beaconFirst() { beaconFirst(true); beaconFirst(false); }

static void locked(const char *name, bool keepMic)
{
	what = name;
	Locked c CARD; c.hw.rxKeepMic = keepMic;
	if (!c.on()) { T(false, "no start"); return; }
	bool seen = false;
	for (auto &s : c.cl.seen) if (s.ssidLen == 8 && !memcmp(s.ssid, "anathema", 8)) seen |= s.security == kWiFiSecWPA2PSK;
	T(seen, "the scan doesn't say WPA2");
	int r = c.join2();
	T(r == kWiFiOK && c.b->linkState == kLinkUp, "join %d, link %u, %s%s", r, c.b->linkState, c.hw.wpa.why.c_str(), c.hw.assocRefusal.c_str());
	if (r) { c.rules(); return; }
	T(c.hw.wpa.state == fw2::Authenticator::Done && c.hw.wpa.handshakes == 1 && c.hw.wpa.micFailures == 0, "the access point isn't content: %s", c.hw.wpa.why.c_str());
	T(c.hw.keyInstalls == 2, "%d keys in the card", c.hw.keyInstalls);
	c.bothWays(0x11);

	/* more than the ring has places, in order, all encrypted by the card, numbers rising (the model looks at those) */
	c.plain.clear(); c.air.clear();
	int before = c.hw.hwEncrypted;
	uint8_t e[114]; memset(e, 0x42, sizeof e); memset(e, 0xff, 6); memcpy(e + 6, c.b->mac, 6); e[12] = 8; e[13] = 0;
	for (int i = 0; i < 600 && kitNs < 400000000000ull; ) { e[14] = (uint8_t)i; e[15] = (uint8_t)(i >> 8); if (c.b->tx(e, sizeof e)) c.serve(5); else i++; }
	c.serve(50);
	T(c.plain.size() == 600 && c.hw.hwEncrypted == before + 600, "%zu read, %d encrypted", c.plain.size(), c.hw.hwEncrypted - before);
	bool order = true, hidden = true;
	for (size_t i = 0; i < c.plain.size(); i++) { auto &f = c.plain[i]; order &= f.size() > 100 && f[f.size() - 100] == (uint8_t)i && f[f.size() - 99] == (uint8_t)(i >> 8); }
	for (auto &f : c.air) hidden &= (f[1] & 0x40) != 0;
	T(order, "in order and whole"); T(hidden, "a data frame went out in the clear");

	/* what must not get in */
	T(c.in(0x21, false, Fake8265::BadMic) == 0, "a wrong MIC got in");
	T(c.in(0x22, true, Fake8265::BadMic) == 0, "a broadcast with a wrong MIC got in");
	c.hw.badMicPlain = true;                        /* the same from a card that hands the text over */
	T(c.in(0x2a, false, Fake8265::BadMic) == 0 && c.in(0x2b, true, Fake8265::BadMic) == 0, "a decrypted frame with a wrong MIC got in");
	T(c.in(0x23) == 1, "the frame after it is gone");
	T(c.in(0x24, false, Fake8265::Replay) == 0, "a packet number twice got in");
	T(c.in(0x25, true) == 1, "broadcast");
	T(c.in(0x26, true, Fake8265::Replay) == 0, "a broadcast's packet number twice got in");
	T(c.in(0x27, false, Fake8265::Plain) == 0, "a frame in the clear got in");
	T(c.in(0x28, true, Fake8265::Plain) == 0, "a broadcast in the clear got in");
	T(c.in(0x29, true, Fake8265::NoKey) == 0, "a frame under a key nobody has got in");
	c.bothWays(0x31);

	/* new group keys, twice: the index goes 1, 2, 1 */
	for (int i = 0; i < 2; i++) {
		T(c.hw.rekeyGroup(), "no group rekey"); c.serve(100);
		T(!c.hw.wpa.groupPending && c.hw.wpa.group2Seen == i + 1, "group key %d not answered: %s", i, c.hw.wpa.why.c_str());
		c.bothWays((uint8_t)(0x41 + i));
	}
	T(c.hw.wpa.deauths == 0 && c.b->linkState == kLinkUp, "the link");

	/* off and on, and the keys are new ones */
	c.b->powerOff();
	T(c.on() && c.join2() == kWiFiOK, "a second time"); c.bothWays(0x51);
	c.b->powerOff();
	c.rules();
}
/* everything through the front door: the requests, the loop that takes them, and what it tells the front end */
static void theLoop()
{
	what = "the control loop";
	Locked c CARD; if (!c.b || c.b->powerOn()) { T(false, "no start"); return; }
	WiFiScanRequest q; memset(&q, 0, sizeof q);
	T(c.b->startScan(q) == kWiFiOK, "scan refused"); c.serve(8000);
	T(c.cl.seen.size() >= 2 && c.cl.scans == 1, "%zu results, %d scans done", c.cl.seen.size(), c.cl.scans);
	WiFiJoinParams p; memset(&p, 0, sizeof p);
	memcpy(p.ssid, "anathema", 8); p.ssidLen = 8; p.security = kWiFiSecWPA2PSK; strcpy(p.passphrase, "correct horse battery");
	T(c.b->join(p) == kWiFiOK, "join refused"); c.serve(3000);
	T(c.cl.state == kLinkUp && c.b->linkState == kLinkUp, "link %u", c.cl.state);
	T(c.hw.rekeyGroup(), "no rekey"); c.serve(200);
	T(c.hw.wpa.group2Seen == 1 && !c.hw.wpa.groupPending, "the new group key isn't answered");
	c.bothWays(0x15);
	T(c.b->disconnect(8) == kWiFiOK, "disconnect refused"); c.serve(200);
	T(c.cl.state == kLinkDown && c.hw.apDeauthsHeard == 1, "link %u, %d deauthentications heard", c.cl.state, c.hw.apDeauthsHeard);
	T(c.b->join(p) == kWiFiOK, "join refused"); c.serve(3000);
	T(c.cl.state == kLinkUp, "link %u the second time", c.cl.state); if (c.cl.state == kLinkUp) c.bothWays(0x16);
	c.hw.wpa.deauth(7); c.serve(100);
	T(c.cl.state == kLinkDown, "sent away, link %u", c.cl.state);
	c.b->powerOff(); c.rules();
}

/* who reads the broadcasts: the card, nobody, or the driver. The log has to say it in one start, whichever way it goes */
static void broadcasts(const char *name, bool card, bool soft, const char *line, const char *sum)
{
	what = name;
	const char *args = kitBootArgs;
	const std::string two = std::string(args) + " anxwifi_swgroup=1";
	if (soft) kitBootArgs = two.c_str();
	{
		Locked c CARD; c.hw.groupInCard = card;
		const bool in = card || soft;
		if (!c.on() || c.join2()) { T(false, "no link"); kitBootArgs = args; return; }
		T(c.hw.keyInstalls == (soft ? 1 : 2), "%d keys in the card", c.hw.keyInstalls);
		{       /* our own broadcast comes back from the access point: not for the front end, but it says who decrypts */
			auto e = c.hw.mgmt(*c.hw.wpaAp, 0x08, (const uint8_t *)"\377\377\377\377\377\377"); e[1] = 0x42;
			memcpy(&e[16], c.b->mac, 6); size_t h = e.size(); e.resize(h + 8 + 40, 0x55); fw2::ccmpHeader(&e[h], ++c.hw.wpa.gtkTxPn, c.hw.wpa.gtkId);
			memcpy(&e[h + 8], "\xaa\xaa\3\0\0\0\x08\6", 8); e = fw2::ccmpSeal(c.hw.wpa.gtk, e.data(), e.size());
			c.hw.deliver(e.data(), (uint32_t)e.size(), -45, c.b->cur.r.channel); size_t was = c.cl.rx.size(); c.serve(10);
			T(c.cl.rx.size() == was && strstr(c.log.c_str(), line), "our own broadcast");
		}
		T(c.in(0x31, true) == in, "broadcast");
		T((strstr(c.log.c_str(), "left one encrypted") != nullptr) == !in, "says who it wasn't");
		T(strstr(c.log.c_str(), line), "doesn't say \"%s\"", line);
		T(c.in(0x32, true, Fake8265::BadMic) == 0, "a wrong MIC got in");
		T(c.in(0x33, true) == in, "the one after it");
		T(c.in(0x34, true, Fake8265::Replay) == 0, "a packet number twice got in");
		T(c.in(0x35, true, Fake8265::Plain) == 0, "one in the clear got in");
		T(c.in(0x36, true, Fake8265::NoKey) == 0, "one under a key nobody has got in");
		T(c.in(0x37) == 1 && c.out(0x38), "to this computer and from it");
		for (int i = 0; i < 2; i++) { T(c.hw.rekeyGroup(), "no rekey"); c.serve(100); T(c.in((uint8_t)(0x41 + i), true) == in, "after new key %d", i); }
		c.serve(31000);
		const char *said = strstr(c.log.c_str(), "in the first 30 s: ");
		T(said && strstr(said, sum), "the sum is \"%.120s\"", said ? said : "missing");
		if (soft) {                             /* gone with the link: nothing of the old network is read in the next */
			c.b->doDisconnect(3, true);
			T(c.join2() == kWiFiOK && c.in(0x51, true) == 1, "the next link");
			T(!c.b->softGtk[2].valid, "a key of the last link is still there");
		}
		c.b->powerOff(); c.rules();
	}
	kitBootArgs = args;
}
/* the card refuses the group keys: the driver reads the broadcasts itself, and those after a new key too */
/* gone at the start: tried again later (an error), never "switched off", which ends the tries; a real switch is still told */
static void goneAtStart()
{
	what = "the card is gone at the start";
	for (uint32_t reads : { 0u, 0xffffffffu }) {
		Card c CARD; if (!c.b) { T(false, "no card"); return; }
		c.hw.cardGone = true; c.hw.goneReads = reads;
		int r = c.b->powerOn(); T(r && r != kWiFiErrRadioOff && !c.b->blocked, "reads 0x%x: %d, blocked %d", reads, r, c.b->blocked);
		c.hw.cardGone = false; r = c.b->powerOn(); T(!r, "back again: %d", r);
		c.b->powerOff();
	}
	Card c CARD; if (!c.b) { T(false, "no card"); return; }
	c.hw.setRfKill(true); int r = c.b->powerOn(); T(r == kWiFiErrRadioOff && c.b->blocked == kRadioSwitchedOff, "the switch: %d", r);
}
static void noMemory()
{
	what = "no memory";
	long calls, early;                              /* early: asked for at attach, and again at the start if they were missing */
	{ kitDmaCalls = 0; Card c CARD; early = kitDmaCalls; if (c.b) c.b->powerOn(); calls = kitDmaCalls; }
	T(calls > 20, "%ld allocations", calls);
	for (long i = 1; i <= calls; i++) {
		const long dma = kitDmaLive, heap = kitMallocLive;
		{ kitDmaCalls = 0; kitDmaFail = i; Card c CARD; if (c.b) { T((c.b->powerOn() == kWiFiOK) == (i <= early), "allocation %ld of %ld (%ld at attach)", i, calls, early); } kitDmaFail = 0; c.rules(); }
		T(kitDmaLive == dma && kitMallocLive == heap, "allocation %ld: something isn't given back", i);
	}
}
/*
 * Every message lost while the receive ring fills to the last place: the card has nowhere to put anything and no news to
 * send, so only a timer that looks at the ring gets it going again. First without the timer (nothing may arrive, else
 * this shows nothing), then with it and the messages still lost, then with the messages back.
 */
static void ringFull()
{
	what = "every interrupt lost while the ring fills";
	Card c CARD; if (!c.b || c.b->powerOn() || c.scan() || c.join()) { T(false, "no link"); return; }
	uint8_t d[24 + 8 + 60] = { 0x08, 0x02 };
	memcpy(d + 4, c.b->mac, 6); memcpy(d + 10, c.b->cur.r.bssid, 6); memcpy(d + 16, "\x02\0\0\0\0\7", 6);
	memcpy(d + 24, "\xaa\xaa\3\0\0\0\x08\0", 8); memset(d + 32, 0x37, 60);
	int n = 0;
	auto some = [&](int k) { while (k--) { n++; d[22] = (uint8_t)(n << 4); d[23] = (uint8_t)(n >> 4); c.hw.deliver(d, sizeof d, -50, c.b->cur.r.channel); } };
	c.hw.packPackets = false; c.cl.rx.clear();
	c.deaf = c.noTimer = true;
	some(700); c.idle(500);
	T(c.hw.rbHead == c.hw.rbWptr && c.hw.rxq.size() > 300, "the ring is not full (%u of %u, %zu wait)", c.hw.rbHead, c.hw.rbWptr, c.hw.rxq.size());
	T(c.cl.rx.empty(), "%zu frames without message or timer", c.cl.rx.size());
	c.noTimer = false; c.idle(2000);
	T(c.cl.rx.size() == 700, "%zu of 700 frames with the timer alone", c.cl.rx.size());
	some(700); c.idle(2000);
	T(c.cl.rx.size() == 1400, "%zu of 1400 frames, messages still lost", c.cl.rx.size());
	c.deaf = false; some(700); c.idle(300);
	T(c.cl.rx.size() == 2100, "%zu of 2100 frames, messages back", c.cl.rx.size());
	c.hw.associated = true;
	T(c.scan() == kWiFiOK, "no scan afterwards");
	c.rules();
}

/* a card that interrupts without end */
static void storm()
{
	what = "a storm of interrupts";
	Locked c CARD; if (!c.on() || c.join2()) { T(false, "no link"); return; }
	c.hw.onIrq = nullptr;                           /* storm.h sends the messages */
	auto feed = [](int n) { auto &h = Card::it()->hw; while (n--) { h.notify(0xfe, std::vector<uint8_t>(16)); h.step(); } };   /* a buffer each */
	auto left = [] { auto &h = Card::it()->hw; return (int)h.rxq.size() + !!(h.intStatus & h.intMask); };
	static decltype(c.b->irq->act) irqAct; static decltype(c.b->poller->act) tickAct;      /* in the work loop, as macOS does it */
	irqAct = c.b->irq->act; tickAct = c.b->poller->act;
	c.b->irq->act = [](OSObject *o, IOInterruptEventSource *s, int n) { auto *w = Card::it()->b->wl; w->closeGate(); irqAct(o, s, n); w->openGate(); };
	c.b->poller->act = [](OSObject *o, IOTimerEventSource *s) { auto *w = Card::it()->b->wl; w->closeGate(); tickAct(o, s); w->openGate(); };
	int f = stormTest(std::string(what).c_str(), feed, left, c.pci, c.b->irq, c.b->poller, &c.b->storm); T(!f, "%d rules broken", f);
	T(c.log.find("interrupts without end") != std::string::npos, "nothing said");
	/* switched off in the middle of one: the card may send messages again, for whoever comes next */
	c.pci->configWrite16(0x52, 0x81);
	auto quiet = [&] { return !(c.pci->cfg[0x52] & 1); };
	for (int i = 0; i < 1000 && !quiet(); i++) { kitNs += 1000000; c.b->irq->act(c.b->irq->owner, c.b->irq, 20); }
	T(quiet(), "not quiet in a storm");
	/* a cause that is there again whenever it was cleared: the frames are taken as they come, the registers left alone */
	size_t late = 0; uint32_t r0 = c.hw.intReads;
	for (int i = 0; i < 1000; i++) {
		kitNs += 1000000; feed(1); c.hw.intStatus |= f8265reg::INT_FH_RX;
		c.b->poller->act(c.b->poller->owner, c.b->poller); late += c.hw.rxq.size();
	}
	T(quiet() && !late && c.hw.intReads - r0 <= 250, "a stale cause in a storm: %zu frames late, its register read %u times in 1000 ms", late, c.hw.intReads - r0);
	c.hw.raiseFwError();
	for (int i = 0; i < 10; i++) { kitNs += 1000000; c.b->poller->act(c.b->poller->owner, c.b->poller); }
	T(quiet() && c.b->fwDead, "the firmware died in a storm, and nobody saw it for 10 ms");
	c.b->powerOff(); T(!quiet() && !c.b->storm.end, "off, and the card still kept quiet");
	c.rules();
}
static void groupRefused()
{
	what = "the card refuses the group keys";
	Locked c CARD; c.hw.groupInCard = false; c.hw.refuseKeys = 1;
	if (!c.on() || c.join2()) { T(false, "no link"); return; }
	T(c.hw.keyInstalls == 1, "%d keys in the card", c.hw.keyInstalls);
	T(c.in(0x31, true), "broadcast");
	T(c.in(0x34, true, Fake8265::Replay) == 0, "a packet number twice got in");
	T(c.in(0x35, true, Fake8265::Plain) == 0, "one in the clear got in");
	T(c.hw.rekeyGroup(), "no rekey"); c.serve(100); T(c.in(0x41, true), "after a new key");
	T(c.in(0x37) == 1 && c.out(0x38), "to this computer and from it");
	c.b->powerOff(); c.rules();
}
/* the card refuses the pairwise key: nothing could be read, so that is no link */
static void pairRefused()
{
	what = "the card refuses the pairwise key";
	Locked c CARD; c.hw.refuseKeys = 2;
	if (!c.on()) { T(false, "no start"); return; }
	int r = c.join2(); T(r != kWiFiOK && c.b->linkState != kLinkUp, "join %d, link %u", r, c.b->linkState);
	c.hw.refuseKeys = 0; r = c.join2(); T(r == kWiFiOK && c.b->linkState == kLinkUp, "the next join %d", r);
	c.b->powerOff(); c.rules();
}
static void groupCard() { broadcasts("broadcasts, read by the card", true, false, "broadcasts under WPA2: decrypted by the card", " 2 left encrypted, 0 decrypted by the driver, 0 unreadable"); }
static void groupLeft() { broadcasts("broadcasts, left encrypted", false, false, "broadcasts under WPA2: the card left one encrypted", " 0 decrypted by the card, "); }
static void groupSoft() { broadcasts("broadcasts, read by the driver", true, true, "broadcasts under WPA2: decrypted by the driver", " 0 decrypted by the card, 0 left encrypted, "); }

static void wpa2() { locked("WPA2", true); }
static void wpa2Stripped() { locked("WPA2, firmware that takes the MIC off", false); }

static void wrongPassword()
{
	what = "a wrong password";
	Locked c CARD; if (!c.on()) { T(false, "no start"); return; }
	int r = c.join2("not the password");
	T(r != kWiFiOK && c.b->linkState == kLinkDown, "join %d, link %u", r, c.b->linkState);
	T(c.hw.wpa.micFailures > 0 && c.hw.wpa.msg3Sent == 0 && c.hw.keyInstalls == 0, "%d wrong MICs, %d keys", c.hw.wpa.micFailures, c.hw.keyInstalls);
	c.serve(20); c.scan();
	T(c.join2() == kWiFiOK, "the right one afterwards"); if (c.b->linkState == kLinkUp) c.bothWays(0x61);
	c.b->powerOff(); c.rules();
}

/* an access point that says things twice: the link comes up, and no packet number is used again (the model looks) */
static void twice(const char *name, void (*set)(fw2::Authenticator &))
{
	what = name;
	Locked c CARD; if (!c.on()) { T(false, "no start"); return; }
	set(c.hw.wpa);
	int r = c.join2();
	T(r == kWiFiOK, "join %d: %s", r, c.hw.wpa.why.c_str()); if (r) { c.rules(); return; }
	for (int i = 0; i < 5; i++) T(c.out((uint8_t)(0x70 + i)) || c.hw.wpa.state != fw2::Authenticator::Done, "frame %d", i);
	c.serve(3000);
	T(c.hw.wpa.state == fw2::Authenticator::Done && c.hw.wpa.deauths == 0 && c.b->linkState == kLinkUp, "state %d, %d deauthentications: %s", c.hw.wpa.state, c.hw.wpa.deauths, c.hw.wpa.why.c_str());
	c.bothWays(0x7a);
	T(c.hw.keyInstalls == 2, "%d keys put in", c.hw.keyInstalls);
	T(c.hw.wpa.msg4Seen == c.hw.wpa.msg3Sent, "message 3 sent %d times, answered %d times", c.hw.wpa.msg3Sent, c.hw.wpa.msg4Seen);
	c.rules();
}
static void msg1Twice() { twice("message 1 twice", [](fw2::Authenticator &w) { w.doubleMsg1 = true; }); }
static void msg4Lost() { twice("message 4 lost", [](fw2::Authenticator &w) { w.dropFirstMsg4 = true; }); }
static void msg3Again() { twice("message 3 again", [](fw2::Authenticator &w) { w.resendMsg3 = true; }); }
static void msg3Clear() { twice("message 3 again, in the clear", [](fw2::Authenticator &w) { w.resendMsg3 = w.resendMsg3Plain = true; }); }
