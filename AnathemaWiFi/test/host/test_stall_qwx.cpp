/*
 * The Qualcomm driver's station code on kit.h: the machine stands still for some seconds in the middle of a wait for the
 * card. What the card said meanwhile still lies in its rings, so nothing is given up before they were looked at; a card that
 * says nothing is given up in the usual time. The watchdog in qwx_xnu.c has test_stall_qwx.c.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#define main lost_main
#include "test_lost_qwx.cpp"
#undef main
#include "wait_limit.h"  /* WaitLimit additions under MIT */
extern "C" {    /* not used here */
int qwx_card_scan(qwx_softc *, const uint8_t *, uint8_t, const uint8_t *, int, int) { return 1; }
void qwx_card_reg_update(qwx_softc *) { }
int qwx_card_switch(qwx_softc *, uint8_t) { return 1; }
int qwx_card_bss(qwx_softc *, const qwx_bss_params *) { return 1; }
void qwx_card_dead(qwx_softc *) { }
int qwx_card_auth(qwx_softc *, const qwx_join *) { return 1; }
int qwx_card_assoc(qwx_softc *) { return 1; }
int qwx_card_run(qwx_softc *, uint16_t) { return 1; }
int qwx_card_channel_ok(qwx_softc *, uint8_t) { return 0; }
}

static uint64_t t0, at, stand, answerAt; static bool stood; static QwxBackend *be;
static void turn()      /* the thread that waited is the first to run after the stand */
{
	uint64_t t = nowMs() - t0;
	if (!stood && stand && t >= at) {
		uint64_t ns = stand * 1000000;
		stood = true; kitNs += ns; answerAt += answerAt ? stand : 0;
		if (card.freeAt) card.freeAt += ns; if (card.flushAt) card.flushAt += ns;
		return;
	}
	if (answerAt && t >= answerAt) { answerAt = 0; be->heardAt = nowNs(); be->post(EV_SCAN_DONE); }
	card.tick();
}
int main()
{
	struct { const char *what; } o = { "" };
	kitQuiet = !getenv("LOUD");
	auto fresh = [&](FakeClient &cl, IOPCIDevice &pci, const char *what, uint64_t when, uint64_t ms) -> QwxBackend & {
		card = {};
		QwxBackend &b = *new QwxBackend(&pci, &pci, &cl);
		b.card = &card; b.cardLock = IOLockAlloc(); b.evLock = IOLockAlloc(); card.b = &b;
		b.up = b.keysSet = b.assocDone = true; b.setLink(kLinkUp, 0);
		o.what = what; t0 = nowMs(); at = when; stand = ms; stood = false; answerAt = 0; be = &b;
		kitOnSleep = turn;
		return b;
	};
	uint8_t e[100] = { 2, 9, 9, 9, 9, 9, 2, 0x11, 0x22, 0x33, 0x44, 0x55, 8, 0 };
	for (uint64_t ms : { 0, 2500, 8000, 60000 }) for (uint64_t when : { 0, 5, 40 }) {
		FakeClient cl; IOPCIDevice pci; const uint8_t key[16] = { 7 };
		{
			QwxBackend &b = fresh(cl, pci, "a new key over the stand", when, ms);
			card.usPerFrame = 1000;
			for (int i = 0; i < 100; i++) b.send(e, sizeof e);
			int r = b.changePairwise(key, 16);
			T(!r && !card.orphans && !card.early, "%llu ms at %llu: %d, %lu in the card when their key went, %lu early", ms, when, r, card.orphans, card.early);
			T(!card.thrown || !ms, "%llu ms at %llu: %lu frames thrown away", ms, when, card.thrown);
		}
		{
			QwxBackend &b = fresh(cl, pci, "frames thrown away over the stand", when, ms);
			card.usPerFrame = 30000; card.flushMs = 60;
			for (int i = 0; i < 100; i++) b.send(e, sizeof e);
			T(b.txFlush() && !card.early, "%llu ms at %llu: no proof, %lu early", ms, when, card.early);
		}
		{       /* a command whose answer takes 100 ms: qwx.c sleeps for it three seconds at most */
			QwxBackend &b = fresh(cl, pci, "a command over the stand", when, ms);
			int chan, r = 0; b.lock(); answerAt = 100;
			while (answerAt && !r) r = qwx_os_tsleep(&b, &chan, "test", 3000000000ull);
			b.unlock();
			T(!r && !(b.events & EV_FW_ERROR), "%llu ms at %llu: %d, events %x", ms, when, r, b.events);
		}
		{
			QwxBackend &b = fresh(cl, pci, "an event over the stand", when, ms);
			answerAt = 100;
			T(b.waitEvents(EV_SCAN_DONE, 400) == EV_SCAN_DONE, "%llu ms at %llu: missed", ms, when);
		}
	}
	for (uint64_t ms : { 0, 8000 }) {       /* a card that says nothing (here nobody wakes the sleeper: he sleeps his time out) */
		FakeClient cl; IOPCIDevice pci;
		QwxBackend &b = fresh(cl, pci, "no answer at all", 0, ms);
		kitOnSleep = [] { uint64_t n = kitNs; turn(); if (kitNs == n) kitNs += 3000000000ull; };
		int chan; b.lock(); int r = qwx_os_tsleep(&b, &chan, "test", 3000000000ull); b.unlock();
		T(r && (b.events & EV_FW_ERROR) && nowMs() - t0 < ms + 3100, "%d, events %x after %llu ms", r, b.events, nowMs() - t0);
		kitOnSleep = turn; t0 = nowMs();
		T(!b.waitEvents(EV_SCAN_DONE, 400) && nowMs() - t0 < 410, "%llu ms", nowMs() - t0);
	}
	{       /* the loop of the control thread: no beacon of its own to miss, so a stand alone does nothing */
		FakeClient cl; IOPCIDevice pci;
		QwxBackend &b = fresh(cl, pci, "8 s with the link up", 5000, 8000);
		kitOnSleep = [] { turn(); if (nowMs() - t0 > 40000) be->quitting = true; };
		b.ctlLoop();
		T(b.linkState == kLinkUp && b.up, "link %d, up %d", b.linkState, (int)b.up);
	}
	/* the firmware fails while it is started, after its last answer: the news must be seen by the start, or heard by the control thread */
	for (int late : { 0, 1, 2 }) {
		FakeClient cl; IOPCIDevice pci; static QwxBackend *b; static int when; when = late; cardDead = false;
		b = &fresh(cl, pci, "the firmware fails during the start", 0, 0);
		b->up = false; b->wl = new IOWorkLoop; b->poller = new IOTimerEventSource;
		cardUp = [] { if (when == 1) { cardDead = true; b->post(EV_FW_ERROR); } return 0; };
		kitOnUnlock = [](IOLock *l) { if (when == 2 && l == b->cardLock) { when = 0; cardDead = true; b->post(EV_FW_ERROR); if (!b->up) b->events = 0; /* as ctlLoop() */ } };
		int r = b->start();
		kitOnUnlock = nullptr; cardUp = nullptr;
		T(late == 1 ? r != 0 && !b->up : !r && b->up, "case %d: start says %d, up %d", late, r, (int)b->up);
		if (late == 2) {
			static int told; told = 0; cl.fatal = [](int) { told++; };
			kitOnSleep = [] { b->quitting = !b->up; };
			WaitLimit notify("late firmware failure notification", 40000);
			b->ctlLoop();
			T(!b->up && told == 1, "nobody heard it: up %d, told %d times", (int)b->up, told);
		}
		cardDead = false;
	}
	printf(bad ? "%d FAILED\n" : "test_stall_qwx: ok\n", bad);
	return bad != 0;
}
