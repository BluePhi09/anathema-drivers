/*
 * What the Qualcomm firmware and the chip's receive queues are told when keys are set, read from the rings to the card, through
 * qwx.c itself: the pairwise key switches the queues' packet number check on; the group key is installed for receiving, leaves the
 * queues alone, and is not named as a key for sending (a default key for sending that is not marked for it is what neither Linux
 * nor OpenBSD ever asks of the card).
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

static int bad;
#define T(c, ...) do { if (!(c)) { bad++; printf("FAIL key: " __VA_ARGS__); puts(""); } } while (0)
void qwx_os_printf(const char *f, ...) { }
struct mbuf *qwx_m_gethdr(void) { return calloc(1, sizeof(struct mbuf)); }
void qwx_m_clget(struct mbuf *m, uint32_t n) { m->m_buf = m->m_data = calloc(1, n); m->m_paddr = (uintptr_t)m->m_buf; m->m_size = n; m->m_flags |= M_EXT; }
void qwx_m_freem(struct mbuf *m) { if (m) { free(m->m_buf); free(m); } }

enum { REO = 3, CE = 5, N = 64, REOW = sizeof(struct hal_tlv_hdr) / 4 + sizeof(struct hal_reo_update_rx_queue) / 4, CEW = 4 };
static struct qwx_softc *sc;
static uint32_t reo[REOW * N], ce[CEW * N], taken[2];
static void none32(struct qwx_softc *s, uint32_t a, uint32_t v) { }
/* the firmware says that it has the key; so every command to it is looked at before the next */
int qwx_os_tsleep(void *os, void *chan, const char *what, uint64_t ns) { sc->install_key_done = 1; return 0; }

static void ring(int id, uint32_t *base, uint32_t words, uint32_t *tail)
{
	struct hal_srng *r = &sc->hal.srng_list[id];
	r->ring_id = id; r->ring_dir = HAL_SRNG_DIR_SRC; r->entry_size = words; r->num_entries = N; r->ring_size = words * N;
	r->ring_base_vaddr = base; r->u.src_ring.tp_addr = tail; r->u.src_ring.reap_hp = words * N - words;
}

struct seen { int keys, defkey, queues, check; uint32_t flags, idx; };
/* one key set; what went to the firmware (the mbufs in the pipe) and to the receive queues (the command ring) */
static struct seen set(int group, int id)
{
	struct seen s = {0};
	struct ieee80211_key k = { .k_id = id, .k_cipher = IEEE80211_CIPHER_CCMP, .k_len = 16, .k_flags = group ? IEEE80211_KEY_GROUP : IEEE80211_KEY_TX };
	struct qwx_ce_ring *src = sc->ce.ce_pipe[0].src_ring;
	uint32_t r = sc->hal.srng_list[REO].u.src_ring.hp, w = src->write_index;

	T(qwx_add_sta_key(sc, &sc->sc_bss.ni, &k) == 0, "the %s key is refused", group ? "group" : "pairwise");
	for (; w != src->write_index; w = (w + 1) % N) {
		uint8_t *p = (uint8_t *)(uintptr_t)((struct qwx_tx_data *)src->per_transfer_context[w])->map->dm_segs[0].ds_addr;
		uint32_t cmd = ((struct wmi_cmd_hdr *)(p + sizeof(struct ath11k_htc_hdr)))->cmd_id & 0xffffff;
		void *body = p + sizeof(struct ath11k_htc_hdr) + sizeof(struct wmi_cmd_hdr);
		if (cmd == WMI_VDEV_INSTALL_KEY_CMDID) { struct wmi_vdev_install_key_cmd *c = body; s.keys++; s.flags = c->key_flags; s.idx = c->key_idx; }
		if (cmd == WMI_VDEV_SET_PARAM_CMDID && ((struct wmi_vdev_set_param_cmd *)body)->param_id == WMI_VDEV_PARAM_DEF_KEYID) s.defkey++;
	}
	for (; r != sc->hal.srng_list[REO].u.src_ring.hp; r = (r + REOW) % (REOW * N)) {
		struct hal_reo_update_rx_queue *c = (void *)((struct hal_tlv_hdr *)&reo[r])->value;
		s.queues++; s.check += !!(c->info1 & HAL_REO_UPD_RX_QUEUE_INFO1_PN_CHECK);
	}
	return s;
}

int main(void)
{
	static struct ath11k_peer peer;
	struct qwx_ce_ring *src = calloc(1, sizeof *src + N * sizeof(void *));
	struct seen s;

	alarm(60);
	sc = calloc(1, sizeof *sc); TAILQ_INIT(&sc->peers);
	sc->ops.write32 = none32;
	ring(REO, reo, REOW, &taken[0]); ring(CE, ce, CEW, &taken[1]);
	sc->dp.reo_cmd_ring.ring_id = REO;
	for (int i = 0; i < N; i++)		/* (qwx_hal_reo_init_cmd_ring) */
		((struct hal_reo_cmd_hdr *)((struct hal_tlv_hdr *)&reo[i * REOW])->value)->info0 = FIELD_PREP(HAL_REO_CMD_HDR_INFO0_CMD_NUMBER, i + 1);
	for (int i = 0; i < N; i++) {
		struct qwx_tx_data *d = src->per_transfer_context[i] = calloc(1, sizeof *d);
		d->map = calloc(1, sizeof *d->map);
	}
	src->nentries = N; src->nentries_mask = N - 1; src->hal_ring_id = CE;
	sc->ce.ce_pipe[0].src_ring = src;
	sc->htc.sc = sc; sc->wmi.sc = sc; sc->wmi.wmi[0].wmi = &sc->wmi; sc->wmi.wmi[0].tx_ce_desc = 1;
	peer.peer_id = sc->sc_bss.peer_id = 7;
	for (int t = 0; t <= IEEE80211_NUM_TID; t++) { peer.rx_tid[t].active = 1; peer.rx_tid[t].paddr = 0x1000 * (t + 1); }
	TAILQ_INSERT_TAIL(&sc->peers, &peer, entry);

	s = set(0, 0);
	T(s.keys == 1 && s.idx == 0 && s.flags == WMI_KEY_PAIRWISE, "pairwise: %d keys, number %u, flags 0x%x", s.keys, s.idx, s.flags);
	T(s.queues == IEEE80211_NUM_TID + 1 && s.check == s.queues, "pairwise: %d queues told, %d to check", s.queues, s.check);
	T(s.defkey == 0, "pairwise: named as the default key");
	for (int id = 1; id < 3; id++) {
		s = set(1, id);
		T(s.keys == 1 && s.idx == id && s.flags == WMI_KEY_GROUP, "group: %d keys, number %u, flags 0x%x", s.keys, s.idx, s.flags);
		T(s.defkey == 0, "group: key %d is named as the key for sending", id);
		T(s.queues == 0, "group: the packet numbers of %d queues are set anew", s.queues);
	}
	if (!bad) puts("key_qwx: ok");
	return bad;
}
