/*
 * The MediaTek driver's own source on kit.h: the machine stands still for some seconds (a paused VM, a debugger, firmware
 * that keeps every CPU) while the link is up. Nobody listened meanwhile, so the silence says nothing about the access
 * point: the link stays. An access point that is really gone is noticed in the usual time.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include <vector>
#include "mt76card.h"

struct Stand { uint64_t at, ms; };
struct Air {
	std::function<bool(uint64_t)> beacons = [](uint64_t) { return true; };
	std::vector<Stand> stands;
	uint64_t end = 0;
	std::function<void(Card &, uint64_t)> also = [](Card &, uint64_t) {};
	bool cardGoesOn = false;        /* a stand of the CPUs only: the card works on */
	/* what came of it */
	uint64_t downAt = 0, t0 = 0, nextBeacon = 0;
	size_t nth = 0;
};
static Air *air;

static void beacon(Mt76Backend *b)
{
	uint8_t f[60] = { 0x80 };
	memset(f + 4, 0xff, 6); memcpy(f + 10, b->cur.r.bssid, 6); memcpy(f + 16, b->cur.r.bssid, 6);
	f[32] = 100; f[34] = 1; f[37] = 4; memcpy(f + 38, "test", 4);
	b->handleMgmt(f, 42, -50, 6, false, 0, 0, false);
}

static void turn()
{
	Card &c = *Card::it; Air &a = *air;
	uint64_t t = nowMs() - a.t0;
	if (a.nth < a.stands.size() && t >= a.stands[a.nth].at) {
		/* the thread that waited runs first afterwards: what the card has to say still lies in the rings */
		uint64_t ns = a.stands[a.nth++].ms * 1000000ull;
		kitNs += ns;
		if (!a.cardGoesOn) { if (c.freeAt) c.freeAt += ns; c.lateAt += ns; a.nextBeacon += ns / 1000000; }
		return;
	}
	if (t >= a.nextBeacon) { a.nextBeacon = t + 102; if (a.beacons(t)) beacon(c.b); }
	a.also(c, t);
	c.tick();
	if (!a.downAt && c.b->linkState == kLinkDown) a.downAt = t;
	if (t >= a.end) c.b->quitting = true;
}
static void go(Card &c, Air &a)
{
	air = &a; a.t0 = nowMs();
	kitOnSleep = turn;
	c.b->ctlLoop();
	c.b->quitting = false;
}
static void firmwareSaysLost(Mt76Backend *b)
{
	uint8_t e[sizeof(struct mt76_connac2_mcu_rxd) + 16] = {};
	((struct mt76_connac2_mcu_rxd *)e)->eid = MCU_EVENT_BSS_BEACON_LOSS;
	b->handleEvent(e, sizeof e);
}

static void stays(const char *name, Air a, std::function<void(Card &)> set = [](Card &) {})
{
	Card c; set(c);
	go(c, a);
	T(!a.downAt, "link lost at %llu ms", (unsigned long long)a.downAt);
	T(!c.cl.fatal, "the card was started anew");
	T(!c.early && !c.wrongKey, "%lu buffers taken back early, %lu frames under a wrong key", c.early, c.wrongKey);
	printf("%-52s %s, %lu frames sent\n", name, a.downAt ? "LINK LOST" : "link stays", c.sent);
}
static void ends(const char *name, Air a, uint64_t from, uint64_t to, std::function<void(Card &)> set = [](Card &) {})
{
	Card c; set(c);
	go(c, a);
	T(a.downAt >= from && a.downAt <= to, "link lost at %llu ms, not in %llu to %llu", (unsigned long long)a.downAt, (unsigned long long)from, (unsigned long long)to);
	printf("%-52s noticed at %llu ms\n", name, (unsigned long long)a.downAt);
}
#define UNTIL(ms) [](uint64_t t) { return t < (ms); }

int main()
{
	kitQuiet = !getenv("LOUD");
	auto traffic = [](Card &c) { c.load = true; c.usPerFrame = 2000; c.b->txMeter.limit = 64; };

	for (uint64_t ms : { 2500, 8000, 9000, 20000, 60000, 600000 }) {
		char n[80];
		snprintf(n, sizeof n, "stands still for %llu ms", (unsigned long long)ms);
		Air a; a.stands = { { 5000, ms } }; a.end = ms + 30000;
		stays(n, a);
		snprintf(n, sizeof n, "the same under traffic");
		stays(n, a, traffic);
		snprintf(n, sizeof n, "the same, the card went on");
		a.cardGoesOn = true;
		stays(n, a, traffic);
		snprintf(n, sizeof n, "the same, first beacon 1.7 s after it");
		a.cardGoesOn = false;
		a.beacons = [ms](uint64_t t) { return t < 5000 || t > 5000 + ms + 1700; };
		stays(n, a, traffic);
	}
	for (uint64_t at : { 5000, 5400, 5950, 5999 }) {        /* wherever in the wait of the control thread it falls */
		Air a; a.stands = { { at, 8000 } }; a.end = 40000;
		stays("8 s, elsewhere in the wait", a, traffic);
	}
	{       /* the firmware's own word, straight after the stand, before the first beacon is taken */
		Air a; a.stands = { { 5000, 8000 } }; a.end = 30000;
		a.also = [said = false](Card &c, uint64_t t) mutable { if (t > 13000 && !said) { said = true; firmwareSaysLost(c.b); } };
		a.beacons = [](uint64_t t) { return t < 5000 || t > 13300; };
		stays("the firmware says after it: beacons lost", a);
	}
	{       /* a frame the card holds back while later ones go: not taken back after the stand */
		Air a; a.stands = { { 5100, 8000 } }; a.end = 30000;
		stays("a frame held back over the stand", a, [&](Card &c) {
			traffic(c); c.lateMs = 700;
			c.hold = [n = 0](const Held &) mutable { return nowMs() - air->t0 >= 5000 && !n++; };
		});
	}
	{       /* the same, and an event ends the wait of the control thread right after the stand */
		Air a; a.stands = { { 5100, 8000 } }; a.end = 30000;
		a.also = [said = false](Card &c, uint64_t t) mutable { if (t > 13000 && !said) { said = true; c.b->post(EV_SLOT); } };
		stays("the same, with an event at once", a, [&](Card &c) {
			traffic(c); c.lateMs = 700;
			c.hold = [n = 0](const Held &) mutable { return nowMs() - air->t0 >= 5000 && !n++; };
		});
	}
	{       /* many short ones, none of them near the limit */
		Air a; for (int i = 0; i < 20; i++) a.stands.push_back({ 2000 + (uint64_t)i * 4000, 1800 }); a.end = 90000;
		stays("20 stands of 1.8 s", a, traffic);
	}

	/* the access point is really gone */
	{ Air a; a.beacons = UNTIL(5000); a.end = 30000; ends("gone, no stand", a, 12000, 14500); }
	{ Air a; a.beacons = UNTIL(5000); a.end = 30000; ends("gone, under traffic", a, 12000, 14500, traffic); }
	{ Air a; a.beacons = UNTIL(5000); a.stands = { { 5500, 8000 } }; a.end = 60000; ends("gone, then 8 s of stand", a, 20000, 24500, traffic); }
	{ Air a; a.beacons = UNTIL(5000); a.stands = { { 5500, 60000 } }; a.end = 120000; ends("gone, then 60 s of stand", a, 72000, 76500, traffic); }
	{       /* a stand is forgotten once a beacon came after it */
		Air a; a.stands = { { 5000, 60000 } }; a.beacons = UNTIL(80000); a.end = 120000;
		ends("60 s of stand, beacons, then gone", a, 87000, 89500, traffic);
	}
	{
		Air a; a.stands = { { 5000, 60000 }, { 81000, 2000 } }; a.beacons = UNTIL(80000); a.end = 160000;
		ends("the same, with a short stand after that", a, 89000, 92500, traffic);
	}
	{       /* a machine that stands still again and again may take longer, but not for ever */
		Air a; a.beacons = UNTIL(1000); for (int i = 0; i < 30; i++) a.stands.push_back({ 2000 + (uint64_t)i * 4000, 2500 }); a.end = 120000;
		ends("gone, 2.5 s of stand in every 4", a, 9000, 45000);
	}
	{       /* the firmware says so and we hear none either: at once, not after 8 s */
		Air a; a.beacons = UNTIL(5000); a.end = 30000;
		a.also = [said = false](Card &c, uint64_t t) mutable { if (t > 9500 && !said) { said = true; firmwareSaysLost(c.b); } };
		ends("the firmware says it is gone", a, 9500, 9800);
	}
	{       /* and is not believed while we hear them */
		Air a; a.end = 30000;
		a.also = [said = false](Card &c, uint64_t t) mutable { if (t > 9500 && !said) { said = true; firmwareSaysLost(c.b); } };
		stays("the firmware says so, but we hear them", a);
	}
	{       /* a card that sends nothing any more is still found */
		const char *name = "the card hangs"; Card c; traffic(c); c.stuck = true;
		Air a; a.end = 40000; uint64_t at = 0;
		a.also = [&](Card &c, uint64_t t) { if (c.cl.fatal && !at) at = t; };
		go(c, a);
		T(at > 14000 && at < 19000, "started anew at %llu ms", (unsigned long long)at);
	}

	/* a command on its way */
	for (uint64_t ms : { 2900, 8000, 60000 }) {
		const char *name = "a command over the stand"; Card c; uint8_t d[8] = {}; Air a;
		a.stands = { { 0, ms } }; a.end = ~0ull; a.t0 = nowMs(); air = &a; kitOnSleep = turn;
		int r = c.b->mcu(MCU_EXT_CMD(MCU_EXT_CMD_MAC_INIT_CTRL), d, sizeof d, true);
		T(!r && !(c.b->events & EV_FW_ERROR), "%llu ms: %d, events %x", (unsigned long long)ms, r, c.b->events);
	}
	{       /* one that is never answered */
		const char *name = "a command without an answer"; Card c; uint8_t d[8] = {};
		kitOnSleep = nullptr; uint64_t t = nowMs();
		int r = c.b->mcu(MCU_EXT_CMD(MCU_EXT_CMD_MAC_INIT_CTRL), d, sizeof d, true); t = nowMs() - t;
		T(r && (c.b->events & EV_FW_ERROR) && t < 3100, "%d after %llu ms", r, (unsigned long long)t);
	}
	/* a new key: the stand falls in the wait for the frames under the old one */
	for (uint64_t at : { 0, 4, 20, 90 }) {
		const char *name = "a new key over the stand"; Card c; const uint8_t key[16] = { 5 }; Air a;
		c.usPerFrame = 2000; c.offer(60);
		a.stands = { { at, 8000 } }; a.end = ~0ull; a.t0 = nowMs(); air = &a; kitOnSleep = turn;
		int r = c.b->changePairwise(key, 16);
		T(!r && !c.wrongKey && !c.early, "stand at %llu ms: %d, %lu under a wrong key, %lu early", (unsigned long long)at, r, c.wrongKey, c.early);
	}
	printf(bad ? "%d FAILED\n" : "test_stall: ok\n", bad);
	return bad != 0;
}
