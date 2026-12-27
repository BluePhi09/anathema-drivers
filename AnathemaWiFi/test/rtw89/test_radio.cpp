/*
 * The machine's radio switch, and a card whose registers read zero for a while, which looks like a switch that is off (host test):
 * Rtw89Backend.cpp with its control thread's loop on kit.h, and the made-up card of test_pci.c. Wi-Fi has to come back by itself.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include <type_traits>
#include "../host/kit.h"
#include "../../src/rtw89/Rtw89Backend.cpp"

extern "C" {
int card_begin(void); void card_cold(void); void card_zero(int); void card_switch(int); int card_running(void); int card_given_back(void);
int card_join(void); void card_unwired(void); int card_given_up(void); void card_give_up(void); void card_hears(unsigned, unsigned, unsigned); unsigned card_taken(void);
unsigned card_complaints(void); void rtw_os_delay_us(uint32_t); void rtw_os_bus_master(void *, bool); uint64_t rtw_os_now_ns(void); void host_settle(void);
bool anx_fw_get(const char *, const uint8_t **, size_t *) { return false; }
bool anx_fw_need(const char *const *, unsigned) { return true; }
}
extern "C" void rtw_want_start(bool want);
extern "C" {                                            /* no handshake here */
int anx_wpa_pmk_from_passphrase(uint8_t *, const char *, const uint8_t *, size_t) { return 0; }
void anx_wpa_reset(struct anx_wpa *, const uint8_t *, const uint8_t *, size_t) {}
int anx_wpa_wants_snonce(const struct anx_wpa *, const uint8_t *, size_t) { return 0; }
void anx_wpa_default_ie(struct anx_wpa *) {}
int anx_wpa_input(struct anx_wpa *, const uint8_t *, size_t, uint8_t *, size_t *) { return 0; }
}
void rtw_xnu_reserve() {} void rtw_xnu_detach() {} void rtw_xnu_kick() {}
void rtw_xnu_run(bool on) { if (!on) rtw_os_bus_master(nullptr, false); }
bool rtw_xnu_attach(IOPCIDevice *, void (*)(void *), void *) { return true; }
void rtw_xnu_counts(struct rtw_xnu_counts *c) { memset(c, 0, sizeof *c); }

struct Client : WiFiBackendClient {
	int off = 0, on = 0, fatal = 0, down = 0;
	void wifiScanResult(const WiFiScanResult &) override {}
	void wifiScanDone(int) override {}
	void wifiLinkChanged(uint32_t s, int) override { down += s == kLinkDown; }
	void wifiRxPacket(const uint8_t *, size_t) override {}
	void wifiTxSpace() override {}
	void wifiFatalError(int) override { fatal++; }
	void wifiRadioBlocked(int why) override { why ? off++ : on++; }
} cl;
static IOPCIDevice pci;
static Rtw89Backend *b;
static int bad;
#define T(c, ...) do { if (!(c)) { bad++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); putchar('\n'); } } while (0)

/* the control thread's loop for so many seconds, both clocks together */
static uint64_t until, wantAt;						/* wantAt: the driver wants a new start from then on */
static void loopFor(unsigned seconds)
{
	until = kitNs + seconds * 1000000000ull;
	kitOnSleep = [] {
		static uint64_t told;
		if (kitNs - told > 100000000) { told = kitNs; rtw_os_delay_us(100000); host_settle(); }
		if (wantAt && kitNs >= wantAt) { wantAt = 0; rtw_want_start(true); }
		if (kitNs >= until) b->quitting = true;
	};
	b->ctlLoop();
	kitOnSleep = nullptr; b->quitting = false;
}
/* what the front end does: a restart after a failure, a start when the switch lets it */
static bool goesOn(unsigned seconds)
{
	for (unsigned i = 0; i < seconds; i++) {
		int f = cl.fatal, o = cl.on;
		loopFor(1);
		if (cl.fatal != f) { b->powerOff(); b->powerOn(); }
		else if (cl.on != o || (!b->up && !b->awaitRadio && i % 5 == 4)) b->powerOn();	/* (a start that failed: again) */
	}
	return b->up && card_running();
}

static void join()
{
	T(!card_join(), "no link");
	b->inUse[4].set = true; b->setLink(kLinkAssociating, 0); b->setLink(kLinkKeying, 0); b->keysSet = true; b->setLink(kLinkUp, 0);
}

int main()
{
	if (!card_begin()) return 0;
	kitQuiet = !getenv("LOUD");
	pci.cfg[0] = 0xec; pci.cfg[1] = 0x10; pci.cfg[2] = 0x52; pci.cfg[3] = 0xc8;
#ifdef CARD_8852A
	pci.cfg[3] = 0x88;
#endif
	card_cold();
	b = new Rtw89Backend(&pci, &cl);
	KIT_CHECK(b->attach(), "attach");
	T(b->powerOn() == kWiFiOK, "no start");
	loopFor(5);
	T(b->up && !cl.off, "it does not run");

	/* somebody moves the switch */
	card_switch(0); loopFor(5);
	T(!b->up && cl.off == 1 && !cl.on, "switched off: up %d, said off %d on %d", b->up, cl.off, cl.on);
	card_switch(1);
	T(goesOn(5) && cl.on == 1, "switched on again: up %d, said on %d", b->up, cl.on);

	/* switched off with frames in the card that it kept, so that it was given up: seen all the same when the switch goes back */
	card_switch(0); loopFor(5); card_give_up();
	card_switch(1);
	T(goesOn(5), "a card given up while the switch is off never comes back");
	if (!b->up) { b->awaitRadio = false; card_cold(); b->unprobe(); b->powerOn(); }
	cl.off = cl.on = 1;

	/* the setting of its pin is lost: no answer about the switch, and set again */
	card_unwired(); loopFor(5);
	T(b->up && cl.off == 1, "a lost setting taken for the switch");
	card_switch(1); loopFor(3); card_switch(0); loopFor(5);
	T(!b->up && cl.off == 2, "the switch isn't seen after its setting was lost");
	card_switch(1); T(goesOn(5), "not back");

	/* zeros for ten seconds, at different moments of the driver's own round of two seconds */
	for (int k = 0; k < 4; k++) {
		int off = cl.off;
		bool link = k >= 2;                     /* with a link, and frames that the card never reports */
		loopFor(1 + k % 2);
		if (link) join();
		card_zero(1);
		if (link) {
			static const uint8_t e[100] = { 2, 9, 9, 9, 9, 9, 0, 0xe0, 0x4c, 0x12, 0x34, 0x56, 8, 0, 0x45 };
			int n = 0;
			for (int i = 0; i < 40; i++) n += b->tx(e, sizeof e) == kWiFiOK;
			b->service(); T(n > 20, "only %d frames taken", n);
		} goesOn(10); card_zero(0);
		T(goesOn(40), "registers read zero for 10 s%s: no Wi-Fi 40 s later (given up %d; said off %d, on %d, failed %d)", link ? " with a link" : "", card_given_up(), cl.off - off, cl.on, cl.fatal);
		if (!b->up) { b->powerOff(); T(b->powerOn() == kWiFiOK, "not even after off and on"); }
	}
	/* one frame whose packet number was damaged on its way through memory: all after it count as sent before */
	{
		join();
		unsigned was = card_taken(), pn = 1;
		for (int i = 0; i < 20; i++, pn += 20) { card_hears(0, pn, 20); loopFor(1); }
		T(card_taken() - was == 400 && b->linkState == kLinkUp, "%u of 400 frames taken", card_taken() - was);
		/* recorded ones, sent again on a quiet link: none is taken, and nobody is thrown off by them */
		was = card_taken(); cl.down = 0;
		for (int i = 0; i < 15; i++) { card_hears(0, 1 + 20 * (i % 20), 20); loopFor(1); }
		T(card_taken() == was && !cl.down && b->linkState == kLinkUp, "recorded frames: %u taken, link down %d times", card_taken() - was, cl.down);
		card_hears(0x100, pn, 1); was = card_taken(); cl.down = 0;
		int s = 0;
		for (; s < 30 && !cl.down; s++, pn += 20) { card_hears(0, pn, 20); loopFor(1); }
		T(cl.down == 1 && s >= 5 && s <= 9, "after a damaged packet number: link down %d times, %d s", cl.down, s);
		T(card_taken() == was, "%u frames taken again", card_taken() - was);
		join(); card_hears(0, 1, 20);
		T(card_taken() - was == 20, "%u of 20 frames on the new link", card_taken() - was);
		b->setLink(kLinkDown, 0); rtw_sta_leave(0);	/* (or the scans below are those of a joined card) */
	}
	/* a card that answers and hears nothing more, where there were networks: started anew, three times at most, with a pause */
	{
		uint8_t ch[2] = { 1, 6 };
		auto scan = [&](uint8_t channel) { WiFiScanRequest q{}; ch[0] = channel; q.channels[0] = ch[0]; q.nChannels = 1; T(b->startScan(q) == kWiFiOK, "no scan"); return goesOn(4); };
		int was = cl.fatal, at[4] = {}, n = 0;
		for (int i = 0; i < 10; i++) scan(6);
		T(cl.fatal == was, "restarted %d times where there never was a network", cl.fatal - was);
		b->deaf.heard(6, nowMs());
		for (int i = 0; i < 10; i++) scan(1);
		T(cl.fatal == was, "restarted %d times for a channel where nothing was", cl.fatal - was);
		uint64_t t0 = nowMs();		/* (a scan that hears nothing takes its whole time limit here) */
		for (int i = 0; i < 60; i++) { int f = cl.fatal; scan(6); if (cl.fatal != f && n < 4) at[n++] = (int)((nowMs() - t0) / 1000); }
		T(nowMs() - t0 >= 400000, "only %d s looked at", (int)((nowMs() - t0) / 1000));
		T(n == 3 && at[0] >= 10 && at[1] - at[0] >= 60 && at[2] - at[1] >= 120, "%d restarts, after %d, %d, %d s", cl.fatal - was, at[0], at[1], at[2]);
		b->deaf.heard(6, nowMs());
		for (int i = 0; i < 3; i++) scan(6);
		b->deaf.heard(6, nowMs());
		was = cl.fatal;
		for (int i = 0; i < 3; i++) scan(6);
		T(cl.fatal == was && b->up, "restarted though it hears now and then");
		scan(6);
		T(cl.fatal == was + 1 && b->up && card_running(), "after a good time: %d restarts, up %d", cl.fatal - was, b->up);
	}
	/* the driver wants a new start, and wants it again as soon as the card runs: pauses of 20 s, doubled every time */
	{
		b->deaf = {};
		int was = cl.fatal, at[4] = {}, n = 0; uint64_t t0 = nowMs();
		for (int i = 0; i < 400; i++) {
			int f = cl.fatal;
			rtw_want_start(true); goesOn(1);
			if (cl.fatal != f && n < 4) at[n++] = (int)((nowMs() - t0) / 1000);
		}
		T(cl.fatal - was >= 5 && cl.fatal - was <= 6 && at[0] <= 2 && at[1] - at[0] >= 18 && at[1] - at[0] <= 40 && at[2] - at[1] >= 38 && at[3] - at[2] >= 78 && !b->deaf.restarts && b->up && card_running(),
		  "wanted all the time for %d s: %d restarts, after %d, %d, %d, %d s, up %d", (int)((nowMs() - t0) / 1000), cl.fatal - was, at[0], at[1], at[2], at[3], b->up);
		b->deaf = {}; rtw_want_start(false);					/* in the middle of a scan that hears nothing and does not end (40 s) */
		WiFiScanRequest q{}; q.channels[0] = 6; q.nChannels = 1; T(b->startScan(q) == kWiFiOK, "no scan");
		was = cl.fatal; t0 = nowMs(); wantAt = kitNs + 5000000000ull;
		for (int i = 0; i < 60 && cl.fatal == was; i++) goesOn(1);
		T(cl.fatal == was + 1 && nowMs() - t0 >= 5000 && nowMs() - t0 <= 12000 && b->up && card_running(), "wanted during a scan: %d restarts, after %d s, up %d", cl.fatal - was, (int)((nowMs() - t0) / 1000), b->up);
		DeafCard d; int many = 0; uint64_t last = 0, least = ~0ull;	/* a whole day of it */
		for (uint64_t t = 1000000; t < 1000000 + 86400000ull; t += 1000) if (d.restartRight(t)) { if (many++ && t - last < least) least = t - last; last = t; }
		T(many >= 100 && many <= 150 && least >= 20000, "wanted for a day: %d restarts, %d s between two at least", many, (int)(least / 1000));
		many = 0; for (uint64_t t = last + 1200000; t < last + 1230000; t += 1000) many += d.restartRight(t);
		T(many == 2, "after a good time: %d restarts in 30 s", many);
	}
	b->powerOff(); b->unprobe();
	T(card_given_back(), "not everything was given back");
	printf("rtw89 radio switch and zeros: %d failed, %u complaints of the card, said off %d, on %d, failed %d\n", bad, card_complaints(), cl.off, cl.on, cl.fatal);
	fflush(stdout);
	_Exit(bad || card_complaints());
}
