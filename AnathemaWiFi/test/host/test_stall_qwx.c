/*
 * The transmit watchdog of qwx_xnu.c, and the machine stands still for some seconds while frames are on their way: the card
 * gets its time anew. A card that sends nothing any more is still found after five seconds.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include <limits.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#define memset_s(p, n, v, m) memset(p, v, m)
#define snprintf __builtin_snprintf
#include "../../src/qwx/qwx_xnu.c"
#undef printf
#undef free
#undef snprintf
#include <stdio.h>

static int bad, crashed; static uint64_t now = 100000;
void qwx_os_printf(const char *f, ...) { }
void qwx_os_pool_lock(void) { }
void qwx_os_pool_unlock(void) { }
uint64_t qwx_os_uptime_ns(void) { return now * 1000000; }
void qwx_os_timer_kick(void *c, uint64_t ms) { }
void qwx_glue_fw_crash(void *os) { crashed++; }
void qwx_dp_rx_refill_missing(struct qwx_softc *sc) { }
void qwx_dp_tx_free_txbuf(struct qwx_softc *sc, int i, struct dp_tx_ring *r) { r->data[i].m = NULL; r->queued--; }

/* frames in the card, looked at every EACH ms. It reports one every 20 ms until the stand, and the next one LATER ms after
 * it (0: never again). Returns after how many ms of machine time the card was given up, 0: never */
static uint64_t run(uint64_t stand, unsigned each, unsigned later, uint64_t ran)
{
	struct qwx_softc *sc = calloc(1, sizeof *sc);
	uint64_t t = 0, dead = 0, step = each < 20 ? each : 20;

	sc->sc_running = 1; sc->sc_joined = 3; sc->qfullmsk = 1;	/* (a full ring: the watchdog's empty frame does not go) */
	sc->dp.tx_ring[0].queued = 5; sc->scan.state = ATH11K_SCAN_IDLE; crashed = 0;
	for (; t < 5000; t += step, now += step) {
		if (t % 20 == 0) sc->sc_tx_done++;
		if (t % each == 0) qwx_card_timeouts(sc, now);
	}
	now += stand;
	for (t = 0; t < ran && !dead; t += step, now += step) {
		if (later && t >= later && t % 20 == 0) sc->sc_tx_done++;
		if (t % each == 0) qwx_card_timeouts(sc, now);
		if (crashed) dead = t ? t : 1;
	}
	free(sc);
	return dead;
}

int main(void)
{
	static const unsigned each[] = { 100, 5, 1 }, stand[] = { 0, 2600, 5100, 8000, 9000, 60000 };
	unsigned i, k;

	for (i = 0; i < 3; i++) for (k = 0; k < 6; k++) {
		uint64_t d = run(stand[k], each[i], 400, 30000);
		if (d) { bad++; printf("FAIL %u ms of stand, looked at every %u ms: given up after %llu ms\n", stand[k], each[i], (unsigned long long)d); }
		d = run(stand[k], each[i], 0, 30000);
		if (d < 4500 || d > 5300) { bad++; printf("FAIL a card that hangs after %u ms of stand, every %u ms: given up after %llu ms\n", stand[k], each[i], (unsigned long long)d); }
	}
	{	/* a frame that later ones have overtaken: not taken back at once after a stand */
		struct qwx_softc *sc = calloc(1, sizeof *sc); int early, late;

		sc->sc_running = 1; sc->sc_joined = 3; sc->hw_params.tx_ring_size = 4; sc->sc_tx_done_nth = 50;
		sc->dp.tx_ring[0].queued = 1; sc->dp.tx_ring[0].data = calloc(4, sizeof *sc->dp.tx_ring[0].data);
		sc->dp.tx_ring[0].data[1].m = (struct mbuf *)sc; sc->dp.tx_ring[0].data[1].nth = 7; sc->dp.tx_ring[0].data[1].at = now;
		for (i = 0; i < 20; i++, now += 100) { sc->sc_tx_done++; qwx_card_timeouts(sc, now); }
		now += 60000;
		for (i = 0; i < 5; i++, now += 100) { sc->sc_tx_done++; qwx_card_timeouts(sc, now); }
		early = sc->dp.tx_ring[0].queued;
		for (i = 0; i < 10; i++, now += 100) { sc->sc_tx_done++; qwx_card_timeouts(sc, now); }
		late = sc->dp.tx_ring[0].queued;
		if (early != 1 || late != 0) { bad++; printf("FAIL overtaken: %d, then %d\n", early, late); }
	}
	printf(bad ? "%d FAILED\n" : "test_stall_qwx (watchdog): ok\n", bad);
	return bad != 0;
}
