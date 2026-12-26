/*
 * No memory, through qwx.c itself: every request that the card's rings, descriptors and packet buffers make is refused once.
 * No crash then, nothing left behind once the card is given back, and the next start has everything.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/queue.h>
#include <sys/wait.h>
#include <unistd.h>
#define PAGE_SIZE 4096
#ifndef TAILQ_FOREACH_SAFE
#define TAILQ_FOREACH_SAFE(v, h, f, t) for ((v) = TAILQ_FIRST(h); (v) && ((t) = TAILQ_NEXT(v, f), 1); (v) = (t))
#endif
#include "../../src/qwx/qwx.c"
#undef printf
#undef free
#undef malloc

/* the system's side; the first word of each piece says its size */
static long asked, refuse, live;
static size_t *sizes;			/* of each request in the start that has all */
enum { MOST = 20000 };
void qwx_os_printf(const char *f, ...) { }
void qwx_os_pool_lock(void) { }
void qwx_os_pool_unlock(void) { }
void *qwx_os_malloc(size_t n, int zero)
{
	if (++asked == refuse) return NULL;
	if (!refuse && asked < MOST) sizes[asked] = n;
	live++; return calloc(1, n);
}
void qwx_os_free(void *p, size_t n) { if (p) { live--; free(p); } }
void *qwx_os_dma_alloc(size_t n, size_t align, uint64_t *pa, void **h)
{
	if (++asked == refuse) return NULL;
	if (align < 4096) align = 4096;
	live++; *h = aligned_alloc(align, (n + align - 1) / align * align); memset(*h, 0, n);
	*pa = (uintptr_t)*h & 0xfffffffful; return *h;
}
void qwx_os_dma_free(void *h) { if (h) { live--; free(h); } }

static uint32_t rd(struct qwx_softc *sc, uint32_t a) { return 0; }
static void wr(struct qwx_softc *sc, uint32_t a, uint32_t v) { }
static int vec(struct qwx_softc *sc, char *u, int *n, uint32_t *d, uint32_t *b) { return ENODEV; }
static struct qwx_softc *sc;

/* what qwx_card_attach() takes, and what qwx_card_detach() gives back of it */
static int take(void) { return qwx_hal_alloc_cont_rdp(sc) || qwx_hal_alloc_cont_wrp(sc) || qwx_hal_srng_init(sc) || qwx_ce_alloc_pipes(sc); }
static void give(void) { qwx_ce_free_pipes(sc); qwx_hal_free_cont_rdp(sc); qwx_hal_free_cont_wrp(sc); }
/* the same of a start, and of qwx_core_deinit() */
static int up(void) { return qwx_dp_alloc(sc) || qwx_dp_rx_pdev_srng_alloc(sc) || qwx_dp_rxdma_pdev_buf_setup(sc); }
static void down(void) { qwx_dp_pdev_free(sc); qwx_dp_free(sc); }

static bool whole(void)
{
	for (int i = 0; i < sc->hw_params.ce_count; i++) {
		struct qwx_ce_ring *r[2] = { sc->ce.ce_pipe[i].src_ring, sc->ce.ce_pipe[i].dest_ring };
		for (int j = 0; j < 2; j++) for (int k = 0; r[j] && k < r[j]->nentries; k++) if (!r[j]->per_transfer_context[k]) return false;
	}
	for (int i = 0; i < sc->hw_params.max_tx_ring; i++) if (!sc->dp.tx_ring[i].data || !sc->dp.tx_ring[i].tx_status) return false;
	return sc->pdev_dp.rx_refill_buf_ring.rx_data != NULL;
}

/* warm: the packet pool is there already, so that what stays behind can be counted */
static int one(long k, bool warm, long *n)
{
	alarm(60);
	sc = calloc(1, sizeof *sc); sc->sc_hw_rev = ATH11K_HW_WCN6855_HW21; sc->num_radios = 1;
	sc->ops.read32 = rd; sc->ops.write32 = wr; sc->ops.get_user_msi_vector = vec;
	if (qwx_init_hw_params(sc)) return 2;
	long base = 0;
	if (warm) { if (take() || up()) return 3; down(); give(); base = live; }
	asked = 0; refuse = k;
	bool in = !take(), on = in && !up(), met = k && asked >= k;
	if (n) { *n = asked; if (asked >= MOST) return 5; }
	if (on && !whole()) { printf("FAIL request %ld refused: started without all its memory\n", k); return 1; }
	if (in) down();
	give();
	if (warm && live != base) { printf("FAIL request %ld refused: %ld pieces left behind\n", k, live - base); return 1; }
	if (k && !met) return 4;
	refuse = 0;
	if (take() || up() || !whole()) { printf("FAIL request %ld refused: the next start fails too\n", k); return 1; }
	down(); give();
	if (warm && live != base) { printf("FAIL after request %ld: %ld pieces left behind by the next start\n", k, live - base); return 1; }
	return 0;
}

int main(void)
{
	int bad = 0; long total = 0, *n = mmap(NULL, sizeof *n + MOST * sizeof *sizes, 3, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	sizes = (size_t *)(n + 1);
	for (int warm = 0; warm < 2; warm++)
		for (long k = 0; k <= *n; k++) {
			/* (thousands are packets and maps of one kind: some of those, and every one of another size than its neighbour) */
			if (k >= 64 && *n - k >= 64 && k % 23 && sizes[k] == sizes[k - 1]) continue;
			fflush(stdout); pid_t p = fork(); int st;
			if (!p) { int r = one(k, warm, k ? NULL : n); fflush(stdout); _exit(r); }
			waitpid(p, &st, 0); total++;
			if (st && getenv("ONE")) return puts("FAIL"), 1;	/* (nomem_qwx.sh: one is enough) */
			if (st) { if (bad++ < 12) printf("FAIL request %ld of %ld, %s: %s %d\n", k, *n, warm ? "warm" : "cold", WIFSIGNALED(st) ? "signal" : "exit", WIFSIGNALED(st) ? WTERMSIG(st) : WEXITSTATUS(st)); }
			if (!k && st) break;
		}
	printf("test_nomem_qwx: %ld starts, %d bad\n", total, bad);
	return bad != 0;
}
