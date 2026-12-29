/*
 * What a join with WPA3 or protected management frames needs beside sae.c and pmf.c, the same for every maker's backend: which kind of
 * security the network gets, the exchange of authentication frames, and the second way on networks that offer WPA2 beside WPA3.
 * IwlBackend.cpp, where it comes from, has its own. To be included behind the backend's LOG() and nowMs().
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#pragma once
#include "pmf.h"
#include "sae.h"
#include "sae_fails.h"
#include "wpa.h"

namespace {		/* one for each backend: their log lines differ */

struct Wpa3Join {
	/* CARD: this one can do it. Boot arguments: anxwifi_pmf=0 no protected management frames and no WPA3, =1 also for WPA2 networks that
	 * only offer them; anxwifi_sae=0 no WPA3 */
	bool pmfCan = false, pmfWide = false, saeCan = false;
	void allow(bool card)
	{
		uint32_t arg = 0;
		const bool said = PE_parse_boot_argn("anxwifi_pmf", &arg, sizeof arg);
		pmfCan = card && (!said || arg);
		pmfWide = pmfCan && said;
		arg = 0;
		saeCan = pmfCan && (!PE_parse_boot_argn("anxwifi_sae", &arg, sizeof arg) || arg);
	}
	bool takes(const WiFiJoinParams &p) const
	{
		return p.security == kWiFiSecOpen || p.security == kWiFiSecWPA2PSK ||
		    (p.security == kWiFiSecWPA3SAE && saeCan && !p.hasPMK && !(p.flags & kJoinExternalSupplicant));
	}
	uint32_t security(bool open) const { return open ? kWiFiSecOpen : wpa3 ? kWiFiSecWPA3SAE : kWiFiSecWPA2PSK; }

	/* ---- the running attempt; the control thread's ---- */
	bool wpa3 = false, protect = false;
	bool answered = false;                  /* the access point said something to our authentication (the backend's to set) */
	int choose(const WiFiJoinParams &p, const uint8_t *ies, uint32_t n)
	{
		const uint8_t *rsn = nullptr;
		wpa3 = p.security == kWiFiSecWPA3SAE;
		protect = pskToo = false;
		h2e = must = 0;
		if (p.security == kWiFiSecOpen)
			return kWiFiOK;
		for (uint32_t i = 0; !rsn && i + 2 <= n && i + 2 + ies[i + 1] <= n; i += 2 + ies[i + 1])
			if (ies[i] == 48)
				rsn = ies + i;
		const size_t len = rsn ? 2u + rsn[1] : 0;
		if (wpa3) {
			const size_t pw = strnlen(p.passphrase, sizeof p.passphrase);
			pskToo = anx_sae_offered(rsn, len, &must) && anx_rsn_offers_psk(rsn, len) && pw >= 8 && pw <= 63;
			/* WPA3 without protected management frames is none: such a router can only be joined with WPA2 */
			if (pskToo && (psk || anx_pmf_negotiate(rsn, len, pmfCan, 1) < 0)) {
				LOG("join: this network's WPA2 is taken, not its WPA3 (%s)", psk ? "that failed before" : "without protected management frames");
				wpa3 = false;
			}
		}
		/* the front end's own supplicant would have to know the management key */
		int r = anx_pmf_negotiate(rsn, len, pmfCan && !(p.flags & kJoinExternalSupplicant), wpa3);
		if (r > 0 && !wpa3 && !pmfWide && !anx_pmf_required(rsn, len))
			r = 0;
		if (r < 0) {
			LOG("join: the network requires protected management frames, which %s: refused", pmfCan ? "we cannot agree on" : "are not there or switched off here");
			return kWiFiErrUnsupported;
		}
		protect = r > 0;
		if (wpa3) {
			int only = 0;
			if (!anx_sae_offered(rsn, len, &must)) {
				LOG("join: the access point does not offer WPA3: refused");
				return kWiFiErrUnsupported;
			}
			h2e = anx_sae_offers_h2e(ies, n, &only) || only;
		}
		return kWiFiOK;
	}
	/* the password and our own RSN element; W->spa is set. The password element of WPA3 takes a few milliseconds: now, not when the
	 * access point waits */
	int prepare(struct anx_wpa *w, const WiFiJoinParams &p, const WiFiScanResult &r, const uint8_t *ies)
	{
		if (wpa3) {
			if (anx_sae_start(&sae, h2e, w->spa, r.bssid, r.ssid, r.ssidLen, p.passphrase, strnlen(p.passphrase, sizeof p.passphrase))) {
				LOG("join: no usable password");
				return kWiFiErrInval;
			}
		} else if (p.hasPMK) {
			memcpy(w->pmk, p.pmk, 32);
		} else if (anx_wpa_pmk_from_passphrase(w->pmk, p.passphrase, p.ssid, p.ssidLen)) {
			LOG("join: the passphrase must be 8 to 63 characters");
			return kWiFiErrInval;
		}
		read_random(w->snonce, sizeof w->snonce);
		if (wpa3)
			anx_wpa_sae_ie(w, must, h2e);
		else if (protect)
			anx_wpa_pmf_ie(w);
		else
			anx_wpa_default_ie(w);
		anx_wpa_reset(w, r.bssid, ies, r.iesLen);
		return kWiFiOK;
	}
	const char *name(bool open) const
	{
		return open ? "open" : wpa3 ? (h2e ? "WPA3, hash-to-element" : "WPA3, hunting and pecking") :
		    protect ? "WPA2-PSK, protected management frames" : "WPA2-PSK";
	}

	/* ---- the access point's authentication frames, commit and confirm may come at once: under the backend's event lock ---- */
	void listen(bool on) { got = 0; wanted = on; }
	/* BODY: what follows the header. False: not in an exchange, the frame is somebody else's */
	bool heard(const uint8_t *body, uint32_t len)
	{
		if (!wanted)
			return false;
		if (got < 4 && len && len <= sizeof in[0].body) {
			in[got].len = (uint16_t)len;
			memcpy(in[got++].body, body, len);
		}
		return true;
	}

	/*
	 * WPA3's authentication (802.11 12.4) after prepare() and listen(). Every wait has an end: a commit goes out three times at most (and
	 * once more for each token the access point asks back, two at most), a confirm three times, and all of it has five seconds. Frames
	 * that make no sense are passed over, not answered: anybody can write one. A refusal that has nothing to do with the password is
	 * returned as its 802.11 status (> 0): macOS asks for the password again after kWiFiErrAuth, and the right one would be typed in vain.
	 *
	 * IO.send(body, length) sends an authentication frame. IO.wait(ms) waits for EV of them: kHeard, kNothing in time, kBye for a farewell,
	 * kEnd when the driver ends. IO.cancelled()
	 */
	enum Woken { kNothing, kHeard, kBye, kEnd };
	template <class IO> int authenticate(IOLock *lock, struct anx_wpa *w, IO &&io)
	{
		tried = true;
		int r = exchange(lock, w, io);
		done = !r;
		IOLockLock(lock);
		listen(false);
		anxWipe(in, sizeof in);
		IOLockUnlock(lock);
		anxWipe(&sae, sizeof sae);
		return r;
	}

	/* ---- the whole join ---- */
	/*
	 * On a network that offers WPA2 beside WPA3 (same password) WPA3 is tried first, twice; when it fails for another reason than the
	 * password, or has done so lately (sae_fails.h), the join goes on with WPA2: a router whose WPA3 does not work with us must not cost
	 * the network. That is no less than such a network gave before we could do WPA3, but somebody who disturbs the exchange can bring it
	 * about. A network with WPA3 alone is never joined in another way.
	 *
	 * IO.once() is one attempt; IO.over(): no other one makes sense; IO.keep(): the network is remembered though it was silent;
	 * IO.say(reason) passes on the end of the link that hold() kept back
	 */
	template <class IO> int join(const WiFiJoinParams &p, IO &&io)
	{
		psk = false;
		if (p.security != kWiFiSecWPA3SAE)
			return io.once();
		const uint64_t t0 = nowMs();
		int first = 0;
		const SaeFails before = fails;
		psk = fails.tired(p.ssid, p.ssidLen, t0);
		held = told = false;
		for (int attempt = 0;; attempt++) {
			holding = true;
			answered = tried = done = pskToo = false;
			const int r = io.once();
			holding = false;
			wanted = false;                 /* (an attempt may end before its exchange began) */
			anxWipe(&sae, sizeof sae);
			if (!r) {
				if (!psk && done)
					fails.good();
				return r;
			}
			if (!first || told)
				first = r;
			if (psk && attempt && !answered)
				fails = before;         /* silent to WPA2 as well: it is gone or starting anew, not bad at WPA3 */
			if (psk || !tried || r == kWiFiErrNotUp || io.over())
				break;                  /* WPA3 had no part in it */
			const bool password = !done && r == kWiFiErrAuth;
			fails.failed(p.ssid, p.ssidLen, nowMs(), password ? 2 : done ? SaeFails::kEnough : 3);
			const bool tired = fails.tired(p.ssid, p.ssidLen, nowMs());
			/* macOS allows a join 15 s; what comes too late here is made good by the next request */
			if ((password && !tired) || !pskToo || told || nowMs() - t0 > kSaeLastMs)
				break;
			psk = tired || attempt || nowMs() - t0 > kSaeTwiceMs;
			io.keep();
			LOG("WPA3 failed (%d) on a network that offers WPA2 as well: again with %s", r, psk ? "WPA2" : "WPA3");
		}
		if (held) {
			held = false;
			io.say(heldReason);
		}
		return first;
	}
	/* a new state of the link. True: it is not passed on, join() may try again and says it if that fails too */
	bool hold(uint32_t state, int reason)
	{
		if (state == kLinkDown) {
			if (holding && (tried || held) && !told) {
				if (!held)
					heldReason = reason;
				held = true;
				return true;
			}
		} else if (state == kLinkKeying || state == kLinkUp) {
			told = true;
			held = false;
		}
		return false;
	}

private:
	SaeFails fails;
	struct anx_sae sae = {};
	int h2e = 0, must = 0, heldReason = 0;
	bool psk = false, pskToo = false, tried = false, done = false, holding = false, held = false, told = false;
	struct { uint16_t len; uint8_t body[ANX_SAE_FRAME_MAX]; } in[4];
	uint8_t got = 0;
	bool wanted = false;

	template <class IO> int exchange(IOLock *lock, struct anx_wpa *w, IO &io)
	{
		uint8_t body[ANX_SAE_FRAME_MAX], f[ANX_SAE_FRAME_MAX], rnd[64];
		const uint64_t deadline = nowMs() + 5000;
		int commits = 0, confirms = 0, r = -1;
		bool wrong = false;

		for (int i = 0; i < 8 && r; i++) {
			read_random(rnd, sizeof rnd);
			r = anx_sae_commit(&sae, rnd);
		}
		anxWipe(rnd, sizeof rnd);
		if (r)
			return kWiFiErrIO;
		while (nowMs() < deadline && !io.cancelled()) {
			const bool first = sae.state == ANX_SAE_COMMITTED;
			if (first ? commits >= 3 + (int)sae.tokens : confirms >= 3)
				break;
			(first ? commits : confirms)++;
			const uint32_t n = (uint32_t)(first ? anx_sae_commit_body(&sae, body) : anx_sae_confirm_body(&sae, body));
			if (!n || io.send(body, n))
				LOG("no room for an authentication frame");    /* the next round sends it again */
			const uint64_t until = nowMs() + (first ? 700 : 400);
			for (bool send = false; !send;) {
				uint32_t len = 0;
				IOLockLock(lock);
				if (got) {
					len = in[0].len;
					memcpy(f, in[0].body, len);
					memmove(&in[0], &in[1], --got * sizeof in[0]);
				}
				IOLockUnlock(lock);
				if (!len) {
					const uint64_t now = nowMs();
					if (now >= until)
						break;
					const Woken k = io.wait((uint32_t)(until - now) + 1);
					if (k == kBye || k == kEnd)
						return k == kEnd ? kWiFiErrNotUp : confirms ? kWiFiErrAuth : 16;
					continue;
				}
				answered = true;
				switch (anx_sae_input(&sae, f, len)) {
				case ANX_SAE_DONE:
					memcpy(w->pmk, sae.pmk, sizeof w->pmk);
					return kWiFiOK;
				case ANX_SAE_REFUSED:
					LOG("authentication refused (SAE, status %u%s)", sae.status, sae.status == 15 ? ": wrong password?" :
					    sae.status == 76 ? ": it asks for a token again and again" :
					    sae.status == 77 ? ": it does not take our group, 19" : "");
					return sae.status == 15 || sae.status == 1 ? (int)kWiFiErrAuth : sae.status;
				case ANX_SAE_SEND_COMMIT:
				case ANX_SAE_SEND_CONFIRM:
					send = true;
					break;
				case ANX_SAE_IGNORED:
					wrong |= sae.state == ANX_SAE_CONFIRMED && len >= 40 && f[2] == 2;
					break;
				}
			}
		}
		if (wrong) {
			LOG("the access point's proof does not fit: wrong password?");
			return kWiFiErrAuth;
		}
		LOG("authentication timed out (SAE, %d commits, %d confirms sent)", commits, confirms);
		/* silence before the password played a part is only silence; after our confirm it may mean that it was wrong */
		return confirms ? kWiFiErrTimeout : 16;
	}
};

} /* namespace */
