/*
 * WPA3 and protected management frames in the Realtek driver (host test): Rtw89Backend.cpp on kit.h, rtw89_sta.c and Realtek's own code
 * below it, the made-up card (sending_card.c) and a whole access point (../host/wpa3_ap.h). The cases: ../host/wpa3_cases.h.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "../host/kit.h"
#include "../host/wpa3_ap.h"
#include "../../src/rtw89/Rtw89Backend.cpp"
#define BACKEND Rtw89Backend
#include "../host/wpa3_cases.h"
#ifdef CARD_8852A
enum { DEVICE = 0x8852 };
#else
enum { DEVICE = 0xc852 };
#endif
#include <unistd.h>

extern "C" {
extern int card_slow; extern unsigned card_asked, card_answers;
extern void (*card_sent)(const uint8_t *f, unsigned len, bool enc);
extern uint64_t (*host_clock)(void); extern void (*host_on_worker_sleep)(void); void host_settle(void);
int card_begin(void); void card_anew(void); void card_time(unsigned n); void card_on_sleep(void (*)(void)); void card_hears(const uint8_t *f, unsigned len, bool dec);
unsigned card_ies(const uint8_t **); void card_events(const struct rtw_sta_events *e, void *ctx);
extern int host_mem_fail; extern __thread bool host_mem_spare;
bool anx_fw_get(const char *, const uint8_t **, size_t *) { return false; }
bool anx_fw_need(const char *const *, unsigned) { return true; }
}
void rtw_xnu_reserve() {} void rtw_xnu_detach() {} void rtw_xnu_kick() {} void rtw_xnu_run(bool) {}
bool rtw_xnu_attach(IOPCIDevice *, void (*)(void *), void *) { return true; }
void rtw_xnu_counts(struct rtw_xnu_counts *c) { memset(c, 0, sizeof *c); }

static std::vector<Ap::Heard> onAir;    /* what the card has sent; the access point hears it once the card's lock is free */
static void tick()
{
	static bool busy;
	if (busy) return;
	busy = true;
	if (!B0->pushLock->held) B0->service();
	host_settle();
	host_mem_spare = true; card_time(40); host_mem_spare = false;
	while (!onAir.empty()) { auto h = onAir.front(); onAir.erase(onAir.begin()); AP.heard(h.f, h.dec); }
	AP.tick();
	host_settle();
	busy = false;
}
static void rigNetwork()
{
	Bss &s = B0->bss[0];
	memset(&s, 0, sizeof s);
	s.valid = true;
	memcpy(s.r.bssid, AP.mac, 6);
	memcpy(s.r.ssid, "net", 3); s.r.ssidLen = 3;
	s.r.channel = 36; s.r.band = kWiFiBand5GHz; s.r.rssi = -50; s.r.security = kWiFiSecWPA2PSK; s.r.beaconInterval = 100; s.r.capability = 0x11;
	Bytes r = AP.rsn() + AP.xe + AP.ies;
	memcpy(s.ies, r.data(), r.size()); s.r.iesLen = (uint16_t)r.size();
	s.seenAt = nowMs();
	AP.clear(0x80, Bytes(8, 0) + B({ 100, 0, 0x11, 0 }) + r, kAll);
}
static void rigBeacon() { AP.clear(0x80, Bytes(8, 0) + B({ 100, 0, 0x11, 0 }) + AP.rsn() + AP.xe + AP.ies, kAll); }
static int rigRefuse(int k) { return __atomic_exchange_n(&host_mem_fail, k, __ATOMIC_RELAXED); }
static uint64_t rigDropped() { struct rtw_sta_state st; rtw_sta_get(&st); return st.rx_dropped; }
static void rigNew()
{
	if (!B0) {
		static IOPCIDevice pci;
		B0 = new Rtw89Backend(&pci, &CL, rtw89_card_find(DEVICE));
		KIT_CHECK(B0->attach(), "attach");
		card_events(&staEvents, B0);
		kitOnSleep = tick; card_on_sleep(tick); host_clock = [] { return kitNs; };
		card_sent = [](const uint8_t *f, unsigned n, bool enc) { onAir.push_back({ Bytes((const char *)f, n), enc }); };
		memcpy(B0->mac, "\x00\xe0\x4c\x12\x34\x56", 6);
		memcpy(AP.us, B0->mac, 6); memcpy(AP.mac, "\2\0\0\0\0\1", 6);
		const uint8_t *p; unsigned n = card_ies(&p); AP.ies = Bytes((const char *)p, n);
		AP.now = nowMs;
		AP.to = [](const Bytes &f, bool dec) {
			host_mem_spare = true; card_hears((const uint8_t *)f.data(), (unsigned)f.size(), dec); host_mem_spare = false;
		};
	}
	leave();
	for (int i = 0; i < 5; i++) IOSleep(1);
	card_anew(); onAir.clear();
	B0->startAnew = false; B0->up = true; B0->events = 0;
}

int main()
{
	kitQuiet = !getenv("LOUD");
	if (!card_begin()) { puts("test_wpa3: not run (RTW89_FW not set)"); return 0; }
	allWpa3();
	printf(bad ? "test_wpa3: %d FAILED\n" : "test_wpa3: ok\n", bad);
	fflush(stdout); _exit(bad != 0);
}
