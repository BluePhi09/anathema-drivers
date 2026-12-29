/*
 * WPA3 and protected management frames in the Qualcomm driver (host test): QwxBackend.cpp on kit.h, a made-up card behind qwx_glue.h and a
 * whole access point (wpa3_ap.h). The cases: wpa3_cases.h, and below what is this card's own. What qwx.c does with a management frame
 * before and after: test_mgmt_qwx.c.
 *
 * The card does what the firmware does: it encrypts a protected management frame when it sends it, with the key it has then and under the
 * number in the header it is given; it decrypts one to us and leaves the header and the MIC; what it can't decrypt never gets to the
 * driver; frames to everybody come as they are.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include <signal.h>
#include <sys/time.h>
#include <deque>
#include "kit.h"
#include "../../src/qwx/QwxBackend.cpp"         /* first, so that it brings its own headers */
#include "wpa3_ap.h"
#define BACKEND QwxBackend
#define CARD_ANSWERS_BLOCK_ACK  /* the driver agrees to none; asked for in clear: own() */
#define startAnew up = true, B0->events &= ~EV_FW_ERROR, B0->macDirty
#include "wpa3_cases.h"

struct mbuf { mbuf *next; uint8_t *p; int len; uint64_t note; };
struct qwx_softc {
	struct Tx { Bytes f; uint64_t at; bool data; };
	std::deque<Tx> has;
	std::deque<std::pair<Bytes, bool>> air;                 /* what has come in since the last interrupt */
	bool key = false, joined = false, pmf = false; uint8_t k[16];
	unsigned slowMs = 0, dropped = 0, gone = 0, nth = 0; int refuse = 0;
} card;
/* the Kth thing asked of the card that needs memory is refused */
static bool no() { if (card.refuse < 0) return true; return card.refuse > 0 && !--card.refuse; }

static void onAir()
{
	while (!card.has.empty() && kitNs / 1000000 >= card.has.front().at) {
		auto x = card.has.front(); card.has.pop_front();
		if (!x.data && x.f[1] & 0x40) {
			if (!card.key) { card.gone++; continue; }       /* no key any more: it never goes out */
			T(card.pmf, "a protected frame, and the card doesn't know of the protection");
			T(x.f.size() >= 40, "%zu bytes, no room for the header and the MIC", x.f.size());
			uint64_t n = 0;
			for (int i : { 7, 6, 5, 4, 1, 0 }) n = n << 8 | (uint8_t)x.f[24 + i];
			Bytes w = x.f.substr(0, 24) + x.f.substr(32, x.f.size() - 40);
			const size_t len = w.size();
			w.resize(len + ANX_CCMP_MORE);
			w[1] &= ~0x40;
			anx_ccmp_mgmt_seal(card.k, n, (uint8_t *)&w[0], len);
			T(!memcmp(&w[24], &x.f[24], 8) && n, "the header of a protected frame");
			x.f = w;
		}
		AP.heard(x.f, false);
	}
}
static void rx(const Bytes &f, bool dec)
{
	mbuf *m = new mbuf{};
	const bool data = (f[0] & 0x0c) == 8;
	Bytes w = f;
	if (data && dec) w = f.substr(0, 24) + f.substr(32, f.size() - 40);     /* as the chip hands them on */
	if (!data && !(f[4] & 1) && f[1] & 0x40 && !dec) {
		if (!card.key || w.size() < 41 || !anx_ccmp_mgmt_open(card.k, (uint8_t *)&w[0], w.size())) { card.dropped++; delete m; return; }
	}
	m->len = (int)w.size(); m->p = (uint8_t *)malloc(w.size()); memcpy(m->p, w.data(), w.size());
	if (data) qwx_glue_data_rx(B0, m, -50, dec ? kRxiHwDecrypted : 0);
	else qwx_glue_mgmt_rx(B0, m, -50, 36);
}
extern "C" {
bool anx_fw_get(const char *, const uint8_t **, size_t *) { return false; }
bool anx_fw_need(const char *const *, unsigned) { return true; }
const struct qwx_fw_image qwx_fw_images[1] = {};
struct qwx_softc *qwx_card_attach(void *, volatile void *, size_t, uint64_t) { return &card; }
void qwx_card_detach(qwx_softc *) {} void qwx_card_down(qwx_softc *c) { c->has.clear(); c->key = c->joined = false; } void qwx_card_dead(qwx_softc *) {}
int qwx_card_up(qwx_softc *, const uint8_t *) { return 0; } int qwx_card_is_dead(qwx_softc *) { return 0; }
int qwx_card_key(qwx_softc *c, int pairwise, uint8_t, const uint8_t *key, uint8_t len)
{
	if (no()) return ENOMEM;
	T(len == 16, "a key of %u bytes", len);
	if (pairwise) { memcpy(c->k, key, 16); c->key = true; }
	return 0;
}
int qwx_card_auth(qwx_softc *c, const qwx_join *j) { if (no()) return ENOMEM; c->pmf = j->pmf; c->joined = true; return 0; }
int qwx_card_assoc(qwx_softc *) { return no() ? ENOMEM : 0; } int qwx_card_run(qwx_softc *, uint16_t) { return no() ? ENOMEM : 0; }
void qwx_card_leave(qwx_softc *c) { c->gone += c->has.size(); c->has.clear(); c->key = c->joined = false; }
int qwx_card_tx_mgmt(qwx_softc *c, const uint8_t *f, size_t n) { if (no()) return ENOBUFS; c->has.push_back({ Bytes((const char *)f, n), kitNs / 1000000 + c->slowMs, false }); return 0; }
int qwx_card_tx_data(qwx_softc *c, const uint8_t *h, size_t hl, const uint8_t *b, size_t n)
{
	if (no()) return ENOBUFS;
	c->nth++;
	c->has.push_back({ Bytes((const char *)h, hl) + Bytes((const char *)b, n), kitNs / 1000000, true });
	return 0;
}
static int count(qwx_softc *c, bool data) { int n = 0; for (auto &x : c->has) n += x.data == data; return n; }
int qwx_card_tx_waiting(qwx_softc *c) { return count(c, true); } int qwx_card_mgmt_waiting(qwx_softc *c) { return count(c, false); }
uint32_t qwx_card_tx_mark(qwx_softc *c) { return c->nth + 1; } int qwx_card_tx_before(qwx_softc *c, uint32_t) { return count(c, true); }
int qwx_card_tx_take_back(qwx_softc *, uint32_t, uint64_t) { return 0; } int qwx_card_tx_doubt(qwx_softc *, int) { return 0; }
int qwx_card_tx_flush(qwx_softc *) { return 0; } int qwx_card_tx_null(qwx_softc *) { return 0; }
int qwx_card_intr(qwx_softc *c) { if (c->air.empty()) return 0; while (!c->air.empty()) { auto a = c->air.front(); c->air.pop_front(); rx(a.first, a.second); } return 1; }
uint32_t qwx_card_fwver(qwx_softc *) { return 1; } int qwx_card_has_5ghz(qwx_softc *) { return 1; }
const uint8_t *qwx_card_mac(qwx_softc *) { static uint8_t m[6] = { 0, 3, 0x7f, 1, 2, 3 }; return m; } const char *qwx_card_name(qwx_softc *) { return "test"; }
void qwx_card_counts(qwx_softc *, qwx_counts *c, int) { if (c) *c = {}; }
int qwx_card_rssi(qwx_softc *) { return -50; } void qwx_card_scan_abort(qwx_softc *) {} void qwx_card_set_country(qwx_softc *, const char *) {}
void qwx_card_timeouts(qwx_softc *, uint64_t) {} uint64_t qwx_card_tx_errors(qwx_softc *) { return 0; } int qwx_card_tx_rate(qwx_softc *) { return 0; }
static uint64_t scanAt; static unsigned scanMs;
int qwx_card_scan(qwx_softc *, const uint8_t *, uint8_t, const uint8_t *, int, int) { scanAt = nowMs(); return 0; }
void qwx_card_reg_update(qwx_softc *) {} int qwx_card_switch(qwx_softc *, uint8_t) { return 0; } int qwx_card_bss(qwx_softc *, const qwx_bss_params *) { return 0; }
int qwx_card_channel_ok(qwx_softc *, uint8_t c) { return c == 36; }
uint8_t *qwx_frame_data(mbuf *m, int *len) { *len = m->len; return m->p; } void qwx_frame_free(mbuf *m) { free(m->p); delete m; }
const uint8_t *qwx_frame_iv(mbuf *) { return nullptr; } mbuf *qwx_frame_next(mbuf *m) { return m->next; } void qwx_frame_set_next(mbuf *m, mbuf *n) { m->next = n; }
void qwx_frame_note(mbuf *m, uint64_t n) { m->note = n; } uint64_t qwx_frame_noted(mbuf *m) { return m->note; }
}

static void tick()
{
	static bool busy;
	if (busy || B0->cardLock->held) return;
	busy = true;
	onAir();
	AP.tick();
	if (scanAt && nowMs() - scanAt >= scanMs) { scanAt = 0; B0->post(EV_SCAN_DONE); }
	B0->service(true);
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
}
static void rigBeacon() { AP.clear(0x80, Bytes(8, 0) + B({ 100, 0, 0x11, 0 }) + AP.rsn() + AP.xe + AP.ies, kAll); }
static int rigRefuse(int k) { int was = card.refuse; card.refuse = k; return was; }
static uint64_t rigDropped() { return B0->stats.rxDropped + card.dropped; }
static void rigNew()
{
	if (!B0) {
		static IOPCIDevice pci;
		static uint8_t regs[0x200000] __attribute__((aligned(4096)));
		kitRegs = regs; kitRegsLen = sizeof regs;
		B0 = new QwxBackend(&pci, &pci, &CL);
		KIT_CHECK(B0->attach(), "attach");
		WiFiCapabilities q; B0->getCapabilities(&q);
		T(q.securities & kWiFiSecWPA3SAE, "attach() does not allow WPA3");
		kitOnSleep = tick;
		memcpy(B0->mac, "\x00\x03\x7f\x12\x34\x56", 6);
		memcpy(AP.us, B0->mac, 6); memcpy(AP.mac, "\2\0\0\0\0\1", 6);
		AP.ies = B({ 1, 8, 0x8c, 0x12, 0x98, 0x24, 0xb0, 0x48, 0x60, 0x6c });
		AP.now = nowMs;
		AP.to = [](const Bytes &f, bool dec) { card.air.push_back({ f, dec }); };
	}
	leave();
	for (int i = 0; i < 5; i++) IOSleep(1);
	card.air.clear(); card.has.clear(); card.slowMs = 0; card.refuse = 0;
	B0->startAnew = false; B0->events = 0;
}

/* what is this card's own */
static void own()
{
	for (int k = 0; k < 2; k++) {
		begin("block ack asked for in clear", k); T(go() == kWiFiOK, "%s", kitLastLog); run(20); unsigned n = AP.count(0xd0); AP.clear(0xd0, B({ 3, 0, 9, 2, 0x10, 0, 0, 0x10, 0 })); run(100);
		T(AP.count(0xd0) == n, "answered"); lives("a block ack in clear");
	}
	/* a card that takes its time with management frames: ours at the end still goes out, before the key does */
	begin("a slow card", false); T(go() == kWiFiOK, "%s", kitLastLog); run(20);
	card.slowMs = 60; card.gone = 0; leave();
	T(!card.gone && AP.last(0xc0) && AP.last(0xc0)->open, "%u frames lost with the key", card.gone);
	/* one that never reports them does not hold us up for long */
	begin("a card that never sends it", false); T(go() == kWiFiOK, "%s", kitLastLog); run(20);
	card.slowMs = 100000; { uint64_t t = nowMs(); leave(); T(nowMs() - t < 300, "%llu ms", (unsigned long long)(nowMs() - t)); }
	/* it is told of the protection, and only then */
	begin("the card and WPA2", false, kPlain, 0, 2); T(go() == kWiFiOK && !card.pmf, "told of a protection there is not"); leave();
	/* what the card did open, looked at frame by frame. A refused one must not use up its number either: the genuine one after it counts */
	begin("believed", false); T(go() == kWiFiOK, "%s", kitLastLog); run(20);
	{ static const struct { const char *what; int at, bits; } no[] = { { "for another station", 9, 1 }, { "to everybody", 4, 1 }, { "with more to come", 1, 4 }, { "with an order bit", 1, 0x80 } };
	  for (auto &n : no) {
		Bytes f = AP.sealed(0xc0, kBye7, AP.pn + 50, true); f[n.at] ^= n.bits; uint8_t *p = (uint8_t *)&f[0]; uint32_t len = (uint32_t)f.size();
		T(!B0->believed(p, len) && B0->mgmtRxPn < AP.pn + 50, "one %s, number now %llu", n.what, (unsigned long long)B0->mgmtRxPn); }
	  Bytes f = AP.sealed(0xc0, kBye7, ++AP.pn, true); uint8_t *p = (uint8_t *)&f[0]; uint32_t len = (uint32_t)f.size();
	  B0->pmf.keyed = 0; T(!B0->believed(p, len), "one before there is a key"); B0->pmf.keyed = 1;
	  T(B0->believed(p, len) && len == 26 && p[0] == 0xc0 && p[24] == 7, "a genuine one: %u bytes left", len); }
	/* what is not robust goes out as it is, also under the key */
	{ const Bytes b(6, 0); B0->sendMgmt(0x00b0, (const uint8_t *)b.data(), 6); run(20); T(AP.last(0xb0) && !AP.last(0xb0)->marked, "an authentication frame went out protected"); }
	leave();
	/* a question the card did not take is not one without an answer */
	begin("a question not sent", false); T(go() == kWiFiOK, "%s", kitLastLog); run(20); AP.answers = false; AP.clear(0xc0, kBye7); run(20);
	{ const int asked = B0->pmf.asked; T(asked > 0 && B0->pmf.query, "it does not ask"); B0->pmf.query_sent = 0; card.refuse = -1; B0->saWork(false); card.refuse = 0;
	  T(B0->pmf.asked == asked, "%d counted, %d sent", (int)B0->pmf.asked, asked); }
	AP.answers = true; run(500); lives("the next one"); leave();
	/* the access point's own question in the middle of a scan does not make us count ours */
	begin("both ask during a scan", false); T(go() == kWiFiOK, "%s", kitLastLog); run(20); AP.answers = false; scanMs = 3000;
	AP.in(100, [] { AP.clear(0xc0, kBye7); }); AP.in(2000, [] { AP.ours(0xd0, B({ 8, 0, 7, 7 })); }); AP.in(2900, [] { AP.answers = true; });
	{ WiFiScanRequest q{}; B0->doScan(q); T(AP.count(0xd0) == 2, "%u frames in it, not one question and one answer", AP.count(0xd0)); }
	run(500); lives("after both"); leave(); scanMs = 0;
	/* a scan: the questions wait for its end, no missing answer counts meanwhile, and it isn't cut short */
	begin("a farewell in clear during a scan", false); T(go() == kWiFiOK, "%s", kitLastLog); run(20);
	AP.answers = false; scanMs = 3000;
	AP.in(100, [] { AP.clear(0xc0, kBye7); }); AP.in(1500, [] { AP.answers = true; });
	{ WiFiScanRequest q{}; uint64_t t = nowMs(); int r = B0->doScan(q); t = nowMs() - t;
	  T(r == kWiFiOK && t >= 3000 && t < 7000, "%d after %llu ms", r, (unsigned long long)t); T(AP.count(0xd0) == 1, "%u questions during it", AP.count(0xd0)); }
	run(500); T(AP.count(0xd0) >= 2, "it is not asked again"); lives("after the scan");
	/* a question of the access point is answered during one */
	{ unsigned n = AP.count(0xd0); AP.in(100, [] { AP.ours(0xd0, B({ 8, 0, 7, 7 })); }); WiFiScanRequest q{}; B0->doScan(q);
	  T(AP.count(0xd0) == n + 1 && AP.last(0xd0)->open && AP.last(0xd0)->body == B({ 8, 1, 7, 7 }), "its question during a scan: %u answers", AP.count(0xd0) - n); }
	leave(); scanMs = 0;
	/* a failed card ends the protection too, and with it what was left to say */
	begin("after the link", false); T(go() == kWiFiOK, "%s", kitLastLog); run(20); AP.clear(0xc0, kBye7); IOSleep(1); IOSleep(1); leave();
	T(!B0->pmf.on && !B0->sa.ask && !B0->sa.reply, "protection stays on after the link");
	T(!memmem(B0, sizeof *B0, AP.igtk[0], 16), "the key for all is still in memory");
}

/* a driver that turns in circles while the clock stands still: counted in the time of the processor, so that a busy PC is no failure */
static void circles(int) { printf("FAIL %s: turns in circles, 300 s of the processor\n", what); fflush(stdout); _exit(1); }
int main()
{
	{ const struct itimerval t = { { 0, 0 }, { 300, 0 } }; signal(SIGVTALRM, circles); setitimer(ITIMER_VIRTUAL, &t, nullptr); }
	kitQuiet = !getenv("LOUD");
	allWpa3();
	own();
	printf(bad ? "test_wpa3_qwx: %d FAILED\n" : "test_wpa3_qwx: ok\n", bad);
	fflush(stdout); _exit(bad != 0);
}
