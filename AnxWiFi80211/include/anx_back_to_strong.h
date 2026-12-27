/*
 * Back to the stronger access point. A network of several access points under one name: macOS picks the strongest when
 * it joins and leaves moving on to the driver. Without that a PC that once landed on a far one (the near one was off,
 * or lost its first answers) stays there for as long as the far one is just audible.
 * The rule, for every maker's card alike:
 *   - our own signal is kWeak or less, averaged and at the last reading (the average is late): only then anything is looked for (what Apple documents for a Mac);
 *   - a scan of our own hears the same name with the same protection at least kBetter stronger, twice running;
 *   - then the link is given up, and told to macOS as a lost one: it joins the strongest again by itself;
 *   - after a move a pause, which doubles, so that an access point that comes and goes doesn't take the PC with it.
 * An access point that macOS did not go to after a move is left alone for a long time, and so is the whole matter where
 * macOS did not come back by itself at all (a network it was told not to join automatically).
 * Plain C++ without the kernel: test/test_back.sh runs it on the host. Work loop only: no lock.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef ANX_BACK_TO_STRONG_H
#define ANX_BACK_TO_STRONG_H
#include <stdint.h>
#include <string.h>
#include "wifi_backend.h"

struct AnxBackToStrong {
	enum : int { kWeak = -75, kBetter = 12, kFine = -70 };
	enum : uint32_t {
		kLookMs = 10000, kLookMaxMs = 30000,    /* between two looks; longer each time one finds nothing */
		kAgainMs = 4000,                        /* the second look after a first that found one: the next tick */
		kAllMs = 30000, kAllMaxMs = 300000,     /* between two looks on every channel, not only where the name was heard */
		kPauseMs = 60000, kPauseMaxMs = 600000, /* after a move */
		kCalmMs = 1800000,                      /* no move for this long: the next pause is a short one again */
		kLeftAloneMs = 600000, kLeftAloneMaxMs = 36000000,
		kHelpMs = 10000,                        /* macOS is shown the way to the new one no longer than this */
		kCameBackMs = 20000,                    /* macOS takes a second or two; later than this it wasn't macOS by itself */
		kLookLostMs = 15000,                    /* a card that never says that its scan has ended */
	};
	enum { kRefusers = 4 };

	bool off = false;               /* boot-arg anroam=0 */

	/* the link */
	bool linked = false, open = false;
	bool wpa3 = false;                      /* the link is one: only that counts as the same network. Set after joined() */
	uint8_t name[32] = {}, nameLen = 0, own[6] = {};
	int avg = 0;                    /* our signal, dBm times 16; 0: not measured yet */
	int last = 0;                   /* the last reading alone */
	int readings = 0;               /* in it, up to 4: a first one that is off must not weigh more than the next */
	uint32_t channels[8] = {};      /* where this name was heard, one bit each */
	bool others = false;            /* another access point of this name was heard at all */

	/* the looks */
	bool listening = false;         /* a scan runs whose results count */
	int ownHeard = 0, best = 0;
	uint8_t bestBssid[6] = {};
	uint32_t hits = 0, lookWait = kLookMs, allWait = kAllMs;
	uint64_t lookedMs = 0, allMs = 0;
	bool looked = false, lookedAll = false, all = false;

	/* the moves */
	uint8_t target[6] = {};
	bool moved = false, awaiting = false;
	bool helping = false;
	uint8_t bestChannel = 0, targetChannel = 0;
	uint64_t movedMs = 0, notBeforeMs = 0;
	uint32_t pause = kPauseMs;
	uint8_t stray[32] = {}, strayLen = 0;   /* the network macOS did not come back to: it may be told not to join it itself */
	uint64_t strayUntilMs = 0, strayMs = 0; /* strayMs: the same, 0 while we are in another network */
	struct { uint8_t bssid[6]; uint32_t wait; uint64_t untilMs; } refuser[kRefusers] = {};

	int signal() const { return (avg - 8) / 16; }
	/* somebody who has just come nearer to our own access point has the weak past still in the average */
	bool weak() const { return signal() <= kWeak && last <= kWeak; }

	void joined(const uint8_t *ssid, uint8_t len, bool isOpen, const uint8_t *bssid, uint64_t now)
	{
		if (len > sizeof name)
			len = 0;
		bool same = len == nameLen && !memcmp(name, ssid, len);
		if (awaiting) {
			if (!same || now - movedMs > kCameBackMs) {
				memcpy(stray, name, sizeof stray);
				strayLen = nameLen;
				strayUntilMs = now + kLeftAloneMaxMs;
			}
			else if (memcmp(bssid, target, 6))
				leaveAlone(target, now);
			else
				forgive(target);
		}
		awaiting = helping = false;
		if (!same) {
			memset(channels, 0, sizeof channels);
			others = false;
			memset(name, 0, sizeof name);
			memcpy(name, ssid, len);
			nameLen = len;
		}
		strayMs = strayLen == len && !memcmp(stray, name, sizeof stray) ? strayUntilMs : 0;
		open = isOpen;
		memcpy(own, bssid, 6);
		avg = readings = last = 0;
		hits = 0;
		lookWait = kLookMs;
		allWait = kAllMs;
		looked = lookedAll = listening = false;
		linked = len != 0;
	}

	/* the link is over, whoever ended it: a scan that still runs decides nothing any more */
	void gone() { linked = listening = false; hits = 0; }
	/* somebody left, or switched off: when the next join comes says nothing about the last move */
	void left() { gone(); awaiting = helping = false; }

	/* every 5 s while connected, with the signal in dBm (0: the card doesn't know). True: look now, with request() */
	bool tick(int rssi, uint64_t now)
	{
		if (off || !linked || rssi >= 0)
			return false;
		last = rssi;
		readings += readings < 4;
		avg = ((readings - 1) * avg + 16 * rssi) / readings;
		if (!weak()) {
			hits = 0;
			if (signal() >= kFine)
				lookWait = kLookMs;
			return false;
		}
		if (now < notBeforeMs || now < strayMs)
			return false;
		uint32_t wait = hits ? (uint32_t)kAgainMs : lookWait;
		if (looked && now - lookedMs < wait)
			return false;
		all = !lookedAll || now - allMs >= allWait;
		return all || others;
	}

	/* the scan for this look: our name, called by name so that a hidden network answers too */
	void request(anxwifi::WiFiScanRequest *q) const
	{
		memset(q, 0, sizeof *q);
		memcpy(q->ssid, name, nameLen);
		q->ssidLen = nameLen;
		for (int c = 1; !all && c < 256; c++)
			if (channels[c / 32] >> (c % 32) & 1 && q->nChannels < anxwifi::kWiFiMaxScanChannels)
				q->channels[q->nChannels++] = (uint8_t)c;
	}

	/*
	 * After a loss macOS first listens on the channel it was on, and joins again what it hears there: the weak one
	 * we just left. So its scans take in the channel of the new one; of two it hears it takes the stronger.
	 */
	void lead(anxwifi::WiFiScanRequest *q, uint64_t now)
	{
		helping = helping && now - movedMs < kHelpMs;
		if (!helping || !q->nChannels || q->nChannels >= anxwifi::kWiFiMaxScanChannels)
			return;         /* 0: every channel */
		for (int i = 0; i < q->nChannels; i++)
			if (q->channels[i] == targetChannel)
				return;
		q->channels[q->nChannels++] = targetChannel;
	}

	/* a scan starts, ours or one macOS asked for */
	void begin() { listening = linked && !off; ownHeard = best = 0; }
	/* it was cut short: what it didn't hear says nothing */
	void cut() { listening = false; }

	void heard(const anxwifi::WiFiScanResult &r, uint64_t now)
	{
		if (!linked || r.ssidLen != nameLen || memcmp(r.ssid, name, nameLen) || r.rssi >= 0)
			return;
		channels[r.channel / 32] |= 1u << (r.channel % 32);
		bool us = !memcmp(r.bssid, own, 6);
		others |= !us;
		if (!listening)
			return;
		if (us) {
			ownHeard = r.rssi;
			return;
		}
		if (open ? r.security != anxwifi::kWiFiSecOpen : !(r.security & (wpa3 ? anxwifi::kWiFiSecWPA3SAE : anxwifi::kWiFiSecWPA2PSK)))
			return;
		if ((best && r.rssi <= best) || leftAlone(r.bssid, now))
			return;
		best = r.rssi;
		bestChannel = r.channel;
		memcpy(bestBssid, r.bssid, 6);
	}

	/* the scan has ended. True: give the link up now, bestBssid is the stronger one */
	bool ended(bool ours, uint64_t now)
	{
		bool counts = listening;
		listening = false;
		if (!counts || !avg || !weak() || now < notBeforeMs || now < strayMs)
			return false;
		/* the weaker of two readings may be a moment's: both must be that much behind */
		int mine = ownHeard && ownHeard > signal() ? ownHeard : signal();
		bool hit = best && best - mine >= kBetter;
		if (!hit && !ours)
			return false;   /* macOS may have asked about other names or channels */
		bool apart = !looked || now - lookedMs >= kAgainMs;
		if (ours && all) {
			if (lookedAll)
				allWait = 2 * allWait > kAllMaxMs ? (uint32_t)kAllMaxMs : 2 * allWait;
			lookedAll = true;
			allMs = now;
		}
		if (!hit) {
			hits = 0;
			looked = true;
			lookedMs = now;
			lookWait = 2 * lookWait > kLookMaxMs ? (uint32_t)kLookMaxMs : 2 * lookWait;
			return false;
		}
		if (hits && !apart)
			return false;
		looked = true;
		lookedMs = now;
		if (++hits < 2)
			return false;
		if (!moved || now - movedMs >= kCalmMs)
			pause = kPauseMs;
		notBeforeMs = now + pause;
		pause = 2 * pause > kPauseMaxMs ? (uint32_t)kPauseMaxMs : 2 * pause;
		moved = awaiting = helping = true;
		movedMs = now;
		memcpy(target, bestBssid, 6);
		targetChannel = bestChannel;
		hits = 0;
		return true;
	}

private:
	bool leftAlone(const uint8_t *b, uint64_t now) const
	{
		for (auto &x : refuser)
			if (x.wait && !memcmp(x.bssid, b, 6))
				return now < x.untilMs;
		return false;
	}
	void leaveAlone(const uint8_t *b, uint64_t now)
	{
		auto *e = &refuser[0];
		for (auto &x : refuser)
			if (x.wait && !memcmp(x.bssid, b, 6)) {
				e = &x;
				break;
			} else if (x.untilMs < e->untilMs)
				e = &x;
		bool known = e->wait && !memcmp(e->bssid, b, 6);
		e->wait = !known ? (uint32_t)kLeftAloneMs : 4 * e->wait > kLeftAloneMaxMs ? (uint32_t)kLeftAloneMaxMs : 4 * e->wait;
		memcpy(e->bssid, b, 6);
		e->untilMs = now + e->wait;
	}
	void forgive(const uint8_t *b)
	{
		for (auto &x : refuser)
			if (!memcmp(x.bssid, b, 6))
				x.wait = 0;
	}
};
#endif
