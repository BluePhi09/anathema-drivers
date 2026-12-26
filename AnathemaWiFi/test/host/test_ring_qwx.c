/*
 * The places in a ring that the card writes to our memory, through qwx.c itself: one that is none (outside the ring, in the
 * middle of an entry, past what we wrote) must neither make a walk endless nor hand out entries, and the next right one goes on
 * as if nothing had been. And the descriptors that name memory: only what is there is touched.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/queue.h>
#include <unistd.h>
#define PAGE_SIZE 4096
#ifndef TAILQ_FOREACH_SAFE
#define TAILQ_FOREACH_SAFE(v, h, f, t) for ((v) = TAILQ_FIRST(h); (v) && ((t) = TAILQ_NEXT(v, f), 1); (v) = (t))
#endif
#include "../../src/qwx/qwx.c"
#undef printf
#undef free
#undef malloc

static int bad, checks, said;
void qwx_os_printf(const char *f, ...) { said++; }
#define T(c, ...) do { checks++; if (!(c)) { bad++; printf("FAIL ring: " __VA_ARGS__); puts(""); } } while (0)

enum { WORDS = 4, N = 32, SIZE = WORDS * N };
static struct qwx_softc *sc;
static void none32(struct qwx_softc *s, uint32_t a, uint32_t v) { }
static struct hal_srng *r;
static uint32_t ring[SIZE], at;		/* the card's place in our memory */

static void begin(int dir)
{
	memset(r, 0, sizeof *r); at = 0;
	r->ring_dir = dir; r->entry_size = WORDS; r->num_entries = N; r->ring_size = SIZE; r->ring_base_vaddr = ring;
	if (dir == HAL_SRNG_DIR_SRC) { r->u.src_ring.tp_addr = &at; r->u.src_ring.reap_hp = SIZE - WORDS; }
	else r->u.dst_ring.hp_addr = &at;
}

/* entries handed out until the walk ends; past the ring's size it never would */
static int walk(void)
{
	int n = 0; uint32_t *d;
	qwx_hal_srng_access_begin(sc, r);
	while (n <= N && (d = r->ring_dir == HAL_SRNG_DIR_SRC ? qwx_hal_srng_src_reap_next(sc, r) : qwx_hal_srng_dst_get_next_entry(sc, r))) {
		T(d >= ring && d + WORDS <= ring + SIZE, "an entry outside the ring");
		n++;
	}
	return n;
}

static const uint32_t none[] = { 1, 3, 5 * WORDS + 2, SIZE - 1, SIZE, SIZE + WORDS, 1u << 20, 0x80000000u, ~0u };

int main(void)
{
	alarm(60);
	sc = calloc(1, sizeof *sc); r = &sc->hal.srng_list[3];
	for (unsigned k = 0; k < nitems(none); k++) {
		begin(HAL_SRNG_DIR_DST);
		at = 5 * WORDS; T(walk() == 5, "from the card: 5 entries expected");
		at = none[k]; T(walk() == 0, "from the card: 0x%x is believed", none[k]);
		at = none[k]; T(qwx_hal_srng_dst_num_free(sc, r, 1) == 0, "from the card: 0x%x counts as entries", none[k]);
		at = 9 * WORDS; T(qwx_hal_srng_dst_num_free(sc, r, 1) == 4, "from the card: 4 entries wait after 0x%x", none[k]);
		T(walk() == 4, "from the card: 4 more after 0x%x", none[k]);
		at = 2 * WORDS; T(walk() == N - 7, "from the card: round the end after 0x%x", none[k]);

		begin(HAL_SRNG_DIR_SRC);
		for (int i = 0; i < 10; i++) T(qwx_hal_srng_src_get_next_reaped(sc, r) != NULL, "to the card: no place");
		at = 4 * WORDS; int first = walk(); T(first == 4, "to the card: 4 taken, not %d", first);
		at = none[k]; T(walk() == 0, "to the card: 0x%x is believed", none[k]);
		T(qwx_hal_srng_src_num_free(sc, r, 1) == N - 1 - 6, "to the card: 0x%x changes the free places", none[k]);
		at = 10 * WORDS; T(qwx_hal_srng_src_num_free(sc, r, 1) == N - 1, "to the card: all free after 0x%x", none[k]);
		T(walk() == 6, "to the card: the other 6 after 0x%x", none[k]);
	}
	/* a right place, but one we never got to: those entries are the driver's */
	begin(HAL_SRNG_DIR_SRC);
	for (int i = 0; i < 10; i++) qwx_hal_srng_src_get_next_reaped(sc, r);
	at = 11 * WORDS; T(walk() == 0, "to the card: past what we wrote is believed");
	at = 10 * WORDS; T(walk() == 10, "to the card: all taken");
	at = 9 * WORDS; T(walk() == 0, "to the card: backwards is believed");
	/* the same with the end of the ring in between */
	for (int i = 0; i < N - 4; i++) qwx_hal_srng_src_get_next_reaped(sc, r);
	at = 6 * WORDS; T(walk() == N - 4, "to the card: round the end");
	at = 8 * WORDS; T(walk() == 0, "to the card: past what we wrote, round the end");

	/* a storm of them says so a few times only */
	begin(HAL_SRNG_DIR_DST); said = 0; at = 1;
	for (int i = 0; i < 100000; i++) qwx_hal_srng_access_begin(sc, r);
	T(said > 0 && said < 20, "said %d times", said);

	/*
	 * A place that is one, but not where the card is. It writes entry i as i + 1; what we hand out must be its entries, in
	 * order, each once, and our place never past its own (one ahead of it means a full ring to the card: it stops for ever).
	 */
	sc->ops.write32 = none32;
	for (int wrong = 0; wrong < N; wrong++) for (int lost = 0; lost < 2; lost++) {
		begin(HAL_SRNG_DIR_DST);
		for (int i = 0; i < SIZE; i++) ring[i] = QWX_UNWRITTEN;
		uint32_t card = 0, next = 1, got = 0; said = 0; sc->hal.passed = 0;
		for (int round = 0; round < 40; round++) {
			for (int i = 0; i < 5; i++) {
				if ((card + 1) % N == r->u.dst_ring.tp / WORDS) { T(0, "place %d believed: the card finds its ring full", wrong); goto out; }
				if (!(lost && round == 20 && i == 2)) for (int w = 0; w < WORDS; w++) ring[card * WORDS + w] = next;
				next++; card = (card + 1) % N;
			}
			at = (round == 20 ? wrong : card) * WORDS;
			for (int again = 0; again < 2; again++) {
				uint32_t *d; int n = 0;
				qwx_hal_srng_access_begin(sc, r);
				while (n++ <= N && (d = qwx_hal_srng_dst_get_next_entry(sc, r))) {
					if (lost && got == 20 * 5 + 2) got++;
					T(*d == got + 1, "place %d, lost %d: entry %u instead of %u", wrong, lost, *d, got + 1); got = *d;
				}
				T(n <= N, "place %d: endless", wrong);
				T(qwx_hal_srng_dst_num_free(sc, r, 0) == 0, "place %d: entries counted that aren't there", wrong);
				qwx_hal_srng_access_end(sc, r);
			}
		}
		T(got == 200, "place %d, lost %d: %u of 200 entries", wrong, lost, got);
		T((int)sc->hal.passed == lost && !!said == lost, "place %d: %u passed, said %d", wrong, sc->hal.passed, said);
out:;
	}
	/* a new ring is all unwritten; an entry of which the card wrote one word only is written */
	for (int i = 0; i < SIZE; i++) ring[i] = QWX_UNWRITTEN;
	for (int w = 0; w < WORDS; w++) { ring[w] = 0; T(qwx_hal_srng_dst_written(r, 0), "word %d alone doesn't count", w); ring[w] = QWX_UNWRITTEN; }

	/* receive buffers: number and address of the same one, or it stays the card's */
	static struct qwx_rx_data rxd[8]; static struct qwx_dmamap maps[8]; static struct mbuf mb[8];
	struct dp_rxdma_ring *rr = &sc->pdev_dp.rx_refill_buf_ring; struct ath11k_buffer_addr info;
	rr->rx_data = rxd; rr->bufs_max = 8;
	for (int i = 0; i < 8; i++) { rxd[i].map = &maps[i]; rxd[i].m = &mb[i]; maps[i].dm_segs[0].ds_addr = 0x1200000000ull + i * 0x1000; }
#define NAME(p, i) qwx_hal_rx_buf_addr_info_set(&info, p, FIELD_PREP(DP_RXDMA_BUF_COOKIE_BUF_ID, i), 3)
	said = 0;
	NAME(0x1200003000ull, 5); T(!qwx_dp_rx_buf_take(sc, &info) && !rr->freemap[0], "buffer: another one's address");
	NAME(0x1300003000ull, 3); T(!qwx_dp_rx_buf_take(sc, &info) && !rr->freemap[0], "buffer: another upper half");
	NAME(0x1200003000ull, 3); T(qwx_dp_rx_buf_take(sc, &info) == &rxd[3] && rr->freemap[0] == 8, "buffer: the right one");
	T(!qwx_dp_rx_buf_take(sc, &info), "buffer: twice");
	NAME(0x1200008000ull, 8); T(!qwx_dp_rx_buf_take(sc, &info), "buffer: a number that is none");
	T(said == 2, "buffer: said %d times", said);

	/* link descriptors */
	struct dp_link_desc_bank *b = &sc->dp.link_desc_banks[1];
	static char mem[8 * HAL_LINK_DESC_SIZE];
	b->mem = (void *)1; b->vaddr = (void *)mem; b->paddr = 0x100001000ull; b->size = sizeof mem;
	T(qwx_dp_link_desc_va(sc, 1, b->paddr + 3 * HAL_LINK_DESC_SIZE) == mem + 3 * HAL_LINK_DESC_SIZE, "link: the wrong place");
	T(!qwx_dp_link_desc_va(sc, 1, b->paddr + sizeof mem), "link: past the bank");
	T(!qwx_dp_link_desc_va(sc, 1, b->paddr - HAL_LINK_DESC_SIZE), "link: before the bank");
	T(!qwx_dp_link_desc_va(sc, 1, b->paddr + 4), "link: in the middle");
	memcpy(b + 1, b, sizeof *b); b[1].mem = NULL;
	T(!qwx_dp_link_desc_va(sc, 2, b->paddr), "link: a bank that isn't there");
	memcpy((char *)sc->dp.link_desc_banks + sizeof sc->dp.link_desc_banks, b, sizeof *b);
	T(!qwx_dp_link_desc_va(sc, DP_LINK_DESC_BANKS_MAX, b->paddr), "link: a bank there is no place for");
	printf("test_ring_qwx: %d checks, %d bad\n", checks, bad);
	return bad != 0;
}
