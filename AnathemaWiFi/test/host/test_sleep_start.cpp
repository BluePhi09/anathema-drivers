/*
 * The machine goes to sleep while the card is being started (Realtek, Atheros, QCA6174: Rtw89Backend.cpp on kit.h). A start sleeps for a
 * second in all; until it is over nothing of the driver may be freed, no other start may begin, and after waking the card is asked for
 * again. The station code is a stand-in: it only watches who calls it when.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "kit.h"
enum { kIOPCIConfigSubSystemVendorID = 0x2c };
#include "../../src/rtw89/Rtw89Backend.cpp"
#include <atomic>
#include <thread>
#include <unistd.h>

static std::atomic<int> starts, inside, wrong, removed, stops, result, during;
static std::atomic<bool> bus, stuck;
static int bad;
#define T(c, ...) do { if (!(c)) { bad++; printf("FAIL: "); printf(__VA_ARGS__); putchar('\n'); } } while (0)

extern "C" {
int rtw_sta_probe(void *, uint16_t, uint16_t, uint16_t, uint16_t, const struct rtw_sta_events *, void *) { return 0; }
void rtw_sta_remove(void) { removed++; if (inside) wrong++; }
void rtw_sta_info(uint8_t m[6], char fw[32], unsigned *bands) { memset(m, 2, 6); strcpy(fw, "1"); *bands = 3; }
int rtw_sta_start(const uint8_t *)
{
	starts++; inside++;
	for (int i = 0; i < 100 || (stuck && bus); i++) { usleep(1000); if (i == 30) during++; }      /* waits for the firmware */
	if (!bus) result = -5;
	inside--;
	return result;
}
void rtw_sta_stop(void) { stops++; if (inside) wrong++; }
void rtw_sta_poll(void) {} int rtw_sta_radio_off(void) { return 0; }
int rtw_sta_scan(const struct rtw_sta_scan *) { return -5; } void rtw_sta_scan_abort(void) {}
int rtw_sta_join(const struct rtw_sta_bss *) { return -5; } int rtw_sta_authenticated(void) { return -5; }
int rtw_sta_assoc_body(uint8_t *, size_t, const uint8_t *, size_t, const uint8_t *, size_t) { return -5; }
int rtw_sta_associated(uint16_t, const uint8_t *, size_t) { return -5; } int rtw_sta_authorize(void) { return -5; } int rtw_sta_leave(int) { return 0; }
int rtw_sta_waiting(void) { return 0; } void rtw_sta_wait_begin(void) {} void rtw_sta_drop(void) {}
int rtw_sta_set_key(int, unsigned, const uint8_t *, const uint8_t *) { return -5; } int rtw_sta_tx_mgmt(uint16_t, const uint8_t *, size_t) { return -5; }
int rtw_sta_tx(const uint8_t *, size_t) { return -5; } void rtw_sta_get(struct rtw_sta_state *s) { memset(s, 0, sizeof *s); }
int rtw_os_firmware(const char *, const uint8_t **, size_t *) { return -2; } int rtw_sta_channel_rule(int) { return 2; } void rtw_lnx_receive_all(void) {}
bool anx_fw_get(const char *, const uint8_t **, size_t *) { return false; } bool anx_fw_need(const char *const *, unsigned) { return true; }
}
void rtw_xnu_reserve() {} void rtw_xnu_detach() {} void rtw_xnu_kick() {} void rtw_xnu_run(bool on) { bus = on; }
bool rtw_xnu_attach(IOPCIDevice *, void (*)(void *), void *) { return true; }
void rtw_xnu_counts(struct rtw_xnu_counts *c) { memset(c, 0, sizeof *c); }

struct Client : WiFiBackendClient {
	void wifiScanResult(const WiFiScanResult &) override {} void wifiScanDone(int) override {} void wifiLinkChanged(uint32_t, int) override {}
	void wifiRxPacket(const uint8_t *, size_t) override {} void wifiTxSpace() override {} void wifiFatalError(int) override {}
} cl;

static void sleepDuring(Rtw89Backend *b, UInt32 what, int r, const char *name)
{
	result = r; during = 0; starts = 0; removed = 0; b->slept = false;
	std::atomic<int> got{99};
	std::thread t([&] { got = b->powerOn(); });
	while (!during) usleep(100);
	b->onSleepWake(b, nullptr, what, nullptr, nullptr, 0);
	T(!inside || stuck, "%s: asleep, and the start goes on", name);
	T(stuck || (!b->up && !b->probed && removed >= 1), "%s: up %d, probed %d", name, (int)b->up, (int)b->probed);
	T(!bus, "%s: the card keeps the bus", name);
	T(b->slept, "%s: nobody will ask for the card after waking", name);
	t.join();
	T(starts == 1, "%s: %d starts", name, (int)starts);
	T(!wrong, "%s: the driver was stopped or freed %d times under a start", name, (int)wrong);
	T(!b->up, "%s: up in its sleep", name);
	if (r) T(got != kWiFiOK, "%s: a start that failed is called good", name);
	starts = 0;
	T(b->powerOn() != kWiFiOK && !starts, "%s: a start in its sleep", name);
	wrong = 0;
	b->onSleepWake(b, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0);
	T(b->events & EV_WOKE, "%s: no word of waking", name);
	stuck = false; result = 0;
	T(b->powerOn() == kWiFiOK && b->up, "%s: no start after waking", name);
	b->powerOff(); b->events = 0;
}

int main()
{
	kitOnSleep = [] { usleep(100); };
	auto *pci = new IOPCIDevice;
	auto *b = new Rtw89Backend(pci, &cl);
	T(b->attach(), "no backend");
	sleepDuring(b, kIOMessageSystemWillSleep, 0, "sleep, a good start");
	sleepDuring(b, kIOMessageSystemWillSleep, -5, "sleep, a start that fails");
	sleepDuring(b, kIOMessageSystemWillRestart, 0, "restart");
	stuck = true;
	sleepDuring(b, kIOMessageSystemWillSleep, 0, "sleep, a start that never ends");
	printf(bad ? "test_sleep_start: %d FAILED\n" : "test_sleep_start: ok\n", bad);
	fflush(stdout); _exit(bad != 0);
}
