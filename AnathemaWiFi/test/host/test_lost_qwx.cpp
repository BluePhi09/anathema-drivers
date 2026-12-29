/*
 * The Qualcomm driver's station code (QwxBackend.cpp) on kit.h: the pairwise key changes, or the link ends, while the card
 * holds frames, and some reports get lost. The chip code is not here: the card below keeps the numbers of the frames as
 * qwx_xnu.c does, throws them away when told to, and counts the frames it still holds when a key comes or goes.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include <deque>
#include <functional>
#include <map>
#include "../../src/qwx/QwxBackend.cpp"
#include "../../src/mlme/tx_meter.h"
#include "storm.h"
struct FakeClient : WiFiBackendClient {
	void wifiScanResult(const WiFiScanResult &) override {}
	void wifiScanDone(int) override {}
	void wifiLinkChanged(uint32_t, int) override {}
	void wifiRxPacket(const uint8_t *, size_t) override {}
	void (*fatal)(int) = nullptr;
	void wifiFatalError(int e) override { if (fatal) fatal(e); }
	void wifiTxSpace() override {}
};
static int bad;
struct mbuf { mbuf *next; };
static int stormFrames;
struct qwx_softc {
	struct F { uint32_t nth; bool null, ghost; };         /* GHOST: the watchdog took it back, the card has it all the same */
	std::deque<F> has, late;
	std::map<uint32_t, uint64_t> open;              /* not reported: number, when it was given */
	std::function<bool(const F &)> lose = [](const F &) { return false; }, hold = lose;
	uint32_t nth = 0, usPerFrame = 200; uint64_t freeAt = 0, lateAt = 0; unsigned lateMs = 0, flushMs = 3;
	uint64_t flushAt = 0;
	unsigned long sent = 0, lost = 0, thrown = 0, orphans = 0, early = 0, nulls = 0;
	bool stuck = false, noFlush = false, doubt = false, keyWaits = false;
	QwxBackend *b;
	void report(const F &f) { if (f.ghost) return; if (!open.count(f.nth)) early++; if (lose(f)) lost++; else open.erase(f.nth); }
	void doFlush() { flushAt = 0; if (noFlush) return; for (auto *q : { &has, &late }) { for (auto &f : *q) { thrown += !f.ghost; report(f); } q->clear(); } }
	void tick()
	{
		for (auto f = has.begin(); f != has.end();)
			if (hold(*f)) { lateAt = kitNs + lateMs * 1000000ull; late.push_back(*f); f = has.erase(f); } else ++f;
		if (!late.empty() && kitNs >= lateAt) { for (auto &f : late) { sent++; report(f); } late.clear(); }
		while (!stuck && !has.empty() && freeAt <= kitNs) {
			F f = has.front(); has.pop_front();
			freeAt = (freeAt ? freeAt : kitNs) + usPerFrame * 1000ull;
			sent++; report(f);
		}
		if (has.empty()) freeAt = 0;
		if (flushAt && kitNs >= flushAt) doFlush();
		if (keyWaits) command();
		for (auto *q : { &has, &late }) for (auto &f : *q) if (!f.ghost && !open.count(f.nth)) early++;
	}
	void command()          /* a key: the commands before it are done first */
	{
		if (flushAt) doFlush();
		orphans += has.size() + late.size();
		keyWaits = false;
	}
} card;
extern "C" {
bool anx_fw_get(const char *, const uint8_t **, size_t *) { return false; }
bool anx_fw_need(const char *const *, unsigned) { return true; }
int qwx_card_key(qwx_softc *c, int, uint8_t, const uint8_t *, uint8_t) { c->command(); return 0; }
void qwx_card_leave(qwx_softc *c) { c->command(); }
void (*cardTxMgmt)(const uint8_t *);	/* test_join_tries.cpp */
int qwx_card_tx_mgmt(qwx_softc *, const uint8_t *f, size_t) { if (cardTxMgmt) cardTxMgmt(f); return 0; }
int qwx_card_tx_data(qwx_softc *c, const uint8_t *h, size_t, const uint8_t *, size_t)
{
	if (c->open.size() >= (h[0] == 0x48 ? 255u : 255u - ANX_TX_SPARE)) return ENOSPC;       /* as qwx_xnu.c does */
	c->has.push_back({ ++c->nth, h[0] == 0x48, false }); c->open[c->nth] = kitNs / 1000000;
	return 0;
}
int qwx_card_tx_null(qwx_softc *c) { uint8_t h[24] = { 0x48 }; c->nulls++; return qwx_card_tx_data(c, h, 24, nullptr, 0); }
int qwx_card_tx_waiting(qwx_softc *c) { return (int)c->open.size(); }
int qwx_card_mgmt_waiting(qwx_softc *) { return 0; }
uint32_t qwx_card_tx_mark(qwx_softc *c) { return c->nth + 1; }
int qwx_card_tx_before(qwx_softc *c, uint32_t m) { int n = 0; for (auto &o : c->open) n += o.first < m; return n; }
int qwx_card_tx_take_back(qwx_softc *c, uint32_t m, uint64_t)
{
	int n = 0;
	for (auto o = c->open.begin(); o != c->open.end();) if (o->first < m) { o = c->open.erase(o); n++; } else ++o;
	return n;
}
int qwx_card_tx_doubt(qwx_softc *c, int keep) { bool was = c->doubt; c->doubt &= keep != 0; return was; }
int qwx_card_tx_flush(qwx_softc *c) { c->flushAt = kitNs + c->flushMs * 1000000ull; return 0; }
/* not used here */
const struct qwx_fw_image qwx_fw_images[1] = {};
struct qwx_softc *qwx_card_attach(void *os, volatile void *bar0, size_t bar0_len, uint64_t bar0_phys) { return {}; }
void qwx_card_detach(struct qwx_softc *) { }
void qwx_card_down(struct qwx_softc *) { }
uint32_t qwx_card_fwver(struct qwx_softc *) { return {}; }
int qwx_card_has_5ghz(struct qwx_softc *) { return {}; }
int qwx_card_intr(struct qwx_softc *c)
{
	static mbuf some[64];
	if (!stormFrames) return 0;
	for (int i = 0; i < stormFrames; i++) { some[i].next = c->b->rxHead; c->b->rxHead = &some[i]; }
	stormFrames = 0;
	return 1;
}
const uint8_t *qwx_card_mac(struct qwx_softc *) { static uint8_t m[6]; return m; }
const char *qwx_card_name(struct qwx_softc *) { return ""; }
int qwx_card_rssi(struct qwx_softc *) { return {}; }
void qwx_card_counts(struct qwx_softc *, struct qwx_counts *c, int) { if (c) *c = {}; }
void qwx_card_scan_abort(struct qwx_softc *) { }
void qwx_card_set_country(struct qwx_softc *, const char cc[2]) { }
void qwx_card_timeouts(struct qwx_softc *, uint64_t now_ms) { }
uint64_t qwx_card_tx_errors(struct qwx_softc *) { return {}; }
int qwx_card_tx_rate(struct qwx_softc *) { return {}; }
int (*cardUp)();	/* test_master.cpp */
bool cardDead; int qwx_card_is_dead(struct qwx_softc *) { return cardDead; }
int qwx_card_up(struct qwx_softc *, const uint8_t *mac) { return cardUp ? cardUp() : 0; }
uint8_t *qwx_frame_data(struct mbuf *, int *len) { *len = 0; return {}; }
void qwx_frame_free(struct mbuf *) { }
const uint8_t *qwx_frame_iv(struct mbuf *) { return {}; }
struct mbuf *qwx_frame_next(struct mbuf *m) { return m->next; }
void qwx_frame_note(struct mbuf *, uint64_t) { }
uint64_t qwx_frame_noted(struct mbuf *) { return {}; }
void qwx_frame_set_next(struct mbuf *, struct mbuf *) { }

}
#define T(c, ...) do { if (!(c)) { bad++; printf("FAIL %s: ", o.what); printf(__VA_ARGS__); putchar('\n'); } } while (0)

int main()
{
	kitQuiet = !getenv("LOUD");
	typedef const qwx_softc::F F;
	struct { const char *what; std::function<bool(F &)> lose; unsigned frames; uint32_t us; bool noFlush, stuck, stays, thrown; uint64_t most; } odd[] = {
		{ "nothing lost", [](F &) { return false; }, 200, 200, false, false, true, false, 250 },
		{ "one report lost", [](F &f) { return f.nth % 200 == 100; }, 200, 200, false, false, true, false, 1100 },
		{ "one in ten lost", [](F &f) { return !f.null && !(rand() % 10); }, 200, 200, false, false, true, false, 1100 },
		{ "a ring full of lost reports", [](F &f) { return !f.null; }, 255, 200, false, false, true, false, 1700 },
		{ "one empty frame in two lost as well", [](F &f) { static int k; return !f.null || !(k++ & 1); }, 255, 200, false, false, true, false, 1700 },
		{ "all reports lost", [](F &) { return true; }, 60, 200, false, false, false, false, 1700 },
		{ "a full queue, 5 ms a frame", [](F &) { return false; }, 250, 5000, false, false, true, false, 1500 },
		{ "a full queue, 30 ms a frame", [](F &) { return false; }, 250, 30000, false, false, true, true, 2400 },
		{ "a card that stands still", [](F &) { return false; }, 50, 200, true, true, false, false, 1000 },
	};
	for (auto &o : odd) for (int late = 0; late < 2; late++) {
		if (late && (o.stuck || o.us > 200)) continue;
		FakeClient cl; IOPCIDevice pci;
		uint64_t longest = 0; unsigned anew = 0, down = 0; unsigned long thrown = 0;
		card = {};
		for (int i = 0; i < 20; i++) {
			QwxBackend &b = *new QwxBackend(&pci, &pci, &cl);    /* never freed: only half of it is set up */
			b.card = &card; b.cardLock = IOLockAlloc(); b.evLock = IOLockAlloc(); card.b = &b;
			card.has.clear(); card.late.clear(); card.open.clear(); card.flushAt = 0;
			card.lose = o.lose; card.usPerFrame = o.us; card.noFlush = o.noFlush; card.stuck = o.stuck;
			b.up = b.keysSet = b.assocDone = true; b.setLink(kLinkUp, 0);
			kitOnSleep = [] { card.tick(); };
			uint8_t key[16] = { (uint8_t)i }, e[100] = { 2, 9, 9, 9, 9, 9, 2, 0x11, 0x22, 0x33, 0x44, 0x55, 8, 0 };
			auto offer = [&] { for (unsigned n = 0; n < o.frames; n++) b.send(e, sizeof e); };
			if (late) { card.lateMs = 700; uint32_t which = card.nth + 20; card.hold = [which](F &f) { return f.nth == which; }; }
			card.doubt = i % 5 == 4;
			if (card.doubt && !late) { card.lateAt = kitNs + 900000000ull; card.late.push_back({ 0, false, true }); }
			offer();
			unsigned long was = card.thrown;
			uint64_t t = nowMs(); int r = b.changePairwise(key, 16); t = nowMs() - t;
			if (t > longest) longest = t;
			down += r != 0; thrown += card.thrown - was;
			if (!r) offer();
			b.doDisconnect(3, false);
			anew += (b.events & EV_FW_ERROR) != 0;
			kitOnSleep = nullptr;
		}
		T(down == (o.stays ? 0 : 20), "%u of 20 new keys refused", down);
		T(anew == (o.stays ? 0 : 20), "started anew %u times of 20 on leaving", anew);
		T(!o.stays || !card.orphans, "%lu frames in the card when their key went", card.orphans);
		T(!o.stays || !card.early, "%lu taken back while the card had them", card.early);
		T((thrown != 0) == o.thrown || late || card.lost || !o.stays, "%lu thrown away", thrown);
		T(longest <= o.most + (late ? 700 : 0), "a key took %llu ms", (unsigned long long)longest);
		printf("%s%s: %llu ms at most, %lu sent, %lu lost, %lu thrown away, refused %u, anew %u of 20\n", o.what, late ? ", one frame overtaken" : "",
		    (unsigned long long)longest, card.sent, card.lost, thrown, down, anew);
	}
	{       /* and a card that interrupts without end */
		FakeClient cl; IOPCIDevice pci; card = {};
		QwxBackend &b = *new QwxBackend(&pci, &pci, &cl);
		b.card = &card; b.cardLock = IOLockAlloc(); b.evLock = IOLockAlloc(); card.b = &b; b.up = true;
		auto *o = OSTypeAlloc(AnxQwxTarget); o->initTarget(&b);
		b.irq = IOInterruptEventSource::interruptEventSource(o, [](OSObject *o, IOInterruptEventSource *, int n) { ((AnxQwxTarget *)o)->be->interrupt(n); });
		b.poller = IOTimerEventSource::timerEventSource(o, [](OSObject *o, IOTimerEventSource *) { ((AnxQwxTarget *)o)->be->service(true); });
		bad += stormTest("qwx", [](int n) { stormFrames = n; }, [] { return stormFrames; }, &pci, b.irq, b.poller, &b.storm);
	}
	{       /* WPA3 and protected management frames: macOS is told of them once they are allowed (attach() does), not before */
		WiFiCapabilities c{}; IOPCIDevice pci; FakeClient cl; auto *x = new QwxBackend(&pci, &pci, &cl); x->linkState = kLinkDown; x->getCapabilities(&c);
		if ((c.securities & kWiFiSecWPA3SAE) || (c.flags & kCapProtectedMgmt)) { bad++; printf("FAIL: WPA3 offered\n"); }
		x->w3.allow(true); x->getCapabilities(&c);
		if (!(c.securities & kWiFiSecWPA3SAE) || !(c.flags & kCapProtectedMgmt)) { bad++; printf("FAIL: WPA3 not offered\n"); }
	}
	printf(bad ? "%d FAILED\n" : "test_lost_qwx: ok\n", bad);
	return bad != 0;
}
