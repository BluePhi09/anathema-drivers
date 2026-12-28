/*
 * qwx.c's own way of a received frame, from the chip's descriptor to the backend: a frame to us alone that was under a group
 * key goes no further, nor do the later parts of such an A-MSDU, which come without the frame's header. Pairwise frames, their
 * A-MSDUs and group frames do, group frames with the CCMP header for the host's check.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/queue.h>
#define PAGE_SIZE 4096
#ifndef TAILQ_FOREACH_SAFE
#define TAILQ_FOREACH_SAFE(v, h, f, t) for ((v) = TAILQ_FIRST(h); (v) && ((t) = TAILQ_NEXT(v, f), 1); (v) = (t))
#endif
#include "../../src/qwx/qwx.c"
#undef printf
#undef free
#undef malloc

static int handed, with_iv, bad;
void qwx_glue_data_rx(void *os, struct mbuf *m, int rssi, uint32_t flags) { handed++; with_iv += m->m_aux[1] != 0; qwx_m_freem(m); }
void qwx_os_printf(const char *f, ...) { }
static struct mbuf *mk(void)
{
	struct mbuf *m = calloc(1, sizeof *m);
	m->m_buf = m->m_data = calloc(1, 4096); m->m_size = 4096;
	return m;
}
void qwx_m_freem(struct mbuf *m) { if (m) { free(m->m_buf); free(m); } }
struct mbuf *qwx_m_makespace(struct mbuf *m, int skip, int hlen, int *off)
{
	memmove(m->m_buf + hlen, m->m_data, m->m_len); m->m_data = m->m_buf; m->m_len += hlen; *off = 0;
	return m;
}
#define T(c, ...) do { if (!(c)) { bad++; printf("FAIL: " __VA_ARGS__); puts(""); } } while (0)

static const uint8_t us[6] = { 2, 0x11, 0x22, 0x33, 0x44, 0x55 }, all[6] = { 255, 255, 255, 255, 255, 255 }, ap[6] = { 0x0a, 0xaa };
static struct qwx_softc *sc;

/* one frame of PARTS parts, all to us but the frame itself to TO; LOST: the chip finds the first part's length wrong */
static int frame(const uint8_t *to, unsigned key, uint16_t seq, int parts, int ring, int lost)
{
	static struct qwx_rx_msdu ms[4];
	struct qwx_rx_msdu_list l = TAILQ_HEAD_INITIALIZER(l);
	int before = handed;
	for (int i = 0; i < parts; i++) {
		struct mbuf *m = mk();
		struct hal_rx_desc_wcn6855 *d = &((struct hal_rx_desc *)m->m_buf)->u.wcn6855;
		uint8_t *p = m->m_buf + sc->hw_params.hal_desc_sz, *h = d->hdr_status;
		memset(&ms[i], 0, sizeof ms[i]);
		ms[i].m = m; ms[i].is_first_msdu = !i; ms[i].is_last_msdu = i == parts - 1;
		ms[i].seq_no = seq; ms[i].peer_id = 1; ms[i].ring = ring;
		d->attention.info2 = RX_ATTENTION_INFO2_MSDU_DONE | FIELD_PREP(RX_ATTENTION_INFO2_DCRYPT_STATUS_CODE, RX_DESC_DECRYPT_STATUS_CODE_OK);
		if (!i && (to[0] & 1)) d->attention.info1 = RX_ATTENTION_INFO1_MCAST_BCAST;
		if (!i && lost) d->attention.info1 |= RX_ATTENTION_INFO1_MSDU_LEN_ERR;
		if (!i) d->msdu_end.info2 = RX_MSDU_END_INFO2_FIRST_MSDU_WCN6855;
		d->msdu_start.info1 = 24 + 36; d->msdu_start.info2 = FIELD_PREP(RX_MSDU_START_INFO2_DECAP_FORMAT, DP_RX_DECAP_TYPE_NATIVE_WIFI);
		d->mpdu_start.info1 = RX_MPDU_START_INFO1_ENCRYPT_INFO_VALID;
		d->mpdu_start.info2 = FIELD_PREP(RX_MPDU_START_INFO2_ENC_TYPE, HAL_ENCRYPT_TYPE_CCMP_128);
		if (!i) {				/* only the first one has the frame's own header */
			h[0] = 0x88; h[1] = 0x42; memcpy(h + 4, to, 6); memcpy(h + 10, ap, 6); memcpy(h + 16, ap, 6);
			h[22] = seq << 4; h[23] = seq >> 4; h[24] = parts > 1 ? 0x80 : 0; h[29] = 0x20 | key << 6;
		} else {
			memset(h, 0xff, 40);
		}
		p[0] = 0x08; p[1] = 0x42; memcpy(p + 4, i || parts > 1 ? us : to, 6); memcpy(p + 10, ap, 6); memcpy(p + 16, ap, 6);
		p[24] = p[25] = 0xaa; p[26] = 3; p[30] = 8;
		TAILQ_INSERT_TAIL(&l, &ms[i], entry);
	}
	qwx_dp_rx_process_received_packets(sc, &l, 0);
	return handed - before;
}

int main(void)
{
	sc = calloc(1, sizeof *sc);
	sc->hw_params.hw_ops = &wcn6855_ops;
	sc->hw_params.hal_desc_sz = sizeof(struct hal_rx_desc_wcn6855);
	TAILQ_INIT(&sc->peers);
	T(frame(us, 0, 1, 1, 0, 0) == 1 && !with_iv, "a pairwise frame");
	T(frame(us, 0, 2, 3, 0, 0) == 3, "a pairwise A-MSDU");
	T(frame(all, 1, 7, 1, 0, 0) == 1 && with_iv == 1, "a group frame, with its CCMP header");
	for (unsigned k = 1; k < 4; k++) {
		T(frame(us, k, 3, 1, 0, 0) == 0, "a frame to us alone under group key %u was handed on", k);
		T(frame(us, k, 4, 3, 0, 0) == 0, "parts of an A-MSDU to us alone under group key %u were handed on", k);
		T(frame(all, k, 5, 3, 0, 0) <= 1, "later parts of an A-MSDU to the group were handed on, key %u", k);
	}
	frame(us, 0, 6, 1, 0, 0);
	T(frame(us, 1, 8, 3, 0, 1) == 0, "the rest was judged by the frame before, as the first part was damaged");
	T(frame(us, 0, 9, 3, 1, 0) == 3 && frame(us, 0, 10, 2, 0, 0) == 2, "pairwise A-MSDUs afterwards");
	printf("test_rxkey_qwx: %d failed\n", bad);
	return bad != 0;
}
