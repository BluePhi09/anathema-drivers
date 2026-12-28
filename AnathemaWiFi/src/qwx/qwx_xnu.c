/*
 * qwx_xnu.c: the services of qwx_compat.h that need no IOKit (mbufs, timeouts, firmware lookup), and the operations
 * of qwx_glue.h, which run the chip code of qwx.c the way OpenBSD's qwx_init(), qwx_stop(), qwx_tx(), the key task and
 * the net80211 state machine do (their sequences are followed here; net80211 itself is not used).
 *
 * Copyright (c) 2026 the Anathema project.
 * Parts follow OpenBSD sys/dev/ic/qwx.c 1.153, which is
 * Copyright 2023 Stefan Sperling <stsp@openbsd.org>
 *
 * The order of commands for a country, its channel list and a channel switch is that of Linux's ath11k (reg.c, mac.c),
 * Copyright (c) 2018-2019 The Linux Foundation, Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries,
 * SPDX-License-Identifier: BSD-3-Clause-Clear (the terms are at the top of qwx.c).
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */
#include "qwx_compat.h"

/* as in qwx.c */
#define GENMASK(h, l) (((~0UL) >> (64 - (h) - 1)) & ((~0UL) << (l)))
#define BIT(x)               (1UL << (x))
#define test_bit(i, a)  ((a) & (1 << (i)))
#define clear_bit(i, a) ((a)) &= ~(1 << (i))
#define set_bit(i, a)   ((a)) |= (1 << (i))

#include "qwx_glue.h"
#include "qwxreg.h"
#include "qwxvar.h"

int	qwx_core_init(struct qwx_softc *);
int	qwx_qmi_event_server_arrive(struct qwx_softc *);
int	qwx_mac_start(struct qwx_softc *);
int	qwx_scan(struct qwx_softc *, int);
void	qwx_scan_abort(struct qwx_softc *);
int	qwx_auth(struct qwx_softc *);
int	qwx_deauth(struct qwx_softc *);
int	qwx_assoc(struct qwx_softc *);
int	qwx_run(struct qwx_softc *);
int	qwx_run_stop(struct qwx_softc *);
void	qwx_dp_rx_refill_missing(struct qwx_softc *);
int	qwx_dp_tx(struct qwx_softc *, struct qwx_vif *, uint8_t, struct ieee80211_node *, struct mbuf *);
void	qwx_dp_tx_free_txbuf(struct qwx_softc *, int, struct dp_tx_ring *);
int	qwx_wmi_send_peer_flush_tids_cmd(struct qwx_softc *, const uint8_t *, uint8_t, uint8_t, uint32_t);
int	qwx_mac_mgmt_tx_wmi(struct qwx_softc *, struct qwx_vif *, uint8_t, struct ieee80211_node *, struct mbuf *);
int	qwx_add_sta_key(struct qwx_softc *, struct ieee80211_node *, struct ieee80211_key *);
int	qwx_mac_vdev_stop(struct qwx_softc *, struct qwx_vif *, int);
int	qwx_mac_vdev_restart(struct qwx_softc *, struct qwx_vif *, int);
int	qwx_wmi_vdev_up(struct qwx_softc *, uint32_t, uint32_t, uint32_t, const uint8_t *, uint8_t *, uint32_t, uint32_t);
void	qwx_recalculate_mgmt_rate(struct qwx_softc *, struct ieee80211_node *, uint32_t, uint32_t);
int	qwx_mac_txpower_recalc(struct qwx_softc *, struct qwx_pdev *);
void	qwx_free_peers(struct qwx_softc *);
void	qwx_vif_purge(struct qwx_softc *);
void	qwx_dp_stop_shadow_timers(struct qwx_softc *);
void	qwx_ce_stop_shadow_timers(struct qwx_softc *);
int	qwx_wmi_send_11d_scan_stop_cmd(struct qwx_softc *, uint32_t, uint8_t);
int	qwx_wmi_vdev_set_param_cmd(struct qwx_softc *, uint32_t, uint8_t, uint32_t, uint32_t);
int	qwx_reg_update_chan_list(struct qwx_softc *, uint8_t);
int	qwx_wmi_send_set_current_country_cmd(struct qwx_softc *, int, struct wmi_set_current_country_params *);

/* ---- mbufs ------------------------------------------------------------------------------------------------
 * Buffers come from 64 KiB pieces of DMA memory cut to one of three sizes, and go back to a list of free ones.
 * Larger ones (none on the data path) get memory of their own. One pool for all cards, under a lock of its own in
 * the backend (qwx_os_pool_lock), since a frame can be freed outside the card's lock. */
void	qwx_os_pool_lock(void);
void	qwx_os_pool_unlock(void);

/* (the pool is never given back: the next attach uses it again) */
#define M_FREED	2	/* (with M_EXT in m_flags) on the free list */
static const uint32_t m_classes[] = { 2048, 4096, 16384 };
#define M_CHUNK	65536
static struct mbuf *m_free_list[nitems(m_classes)];

static int
qwx_m_grow(int class)
{
	struct mbuf *hdrs, *list = NULL;
	uint32_t i, n = M_CHUNK / m_classes[class];
	uint64_t pa;
	uint8_t *va;
	void *handle;

	hdrs = qwx_os_malloc(n * sizeof(*hdrs), 1);
	va = hdrs ? qwx_os_dma_alloc(M_CHUNK, 4096, &pa, &handle) : NULL;
	if (va == NULL) {
		if (hdrs)
			qwx_os_free(hdrs, n * sizeof(*hdrs));
		return ENOMEM;
	}
	for (i = 0; i < n; i++) {
		hdrs[i].m_buf = va + i * m_classes[class];
		hdrs[i].m_paddr = pa + i * m_classes[class];
		hdrs[i].m_size = m_classes[class];
		hdrs[i].m_class = class;
		hdrs[i].m_nextpkt = list;
		list = &hdrs[i];
	}
	qwx_os_pool_lock();
	hdrs[0].m_nextpkt = m_free_list[class];
	m_free_list[class] = list;
	qwx_os_pool_unlock();
	return 0;
}

static struct mbuf *
qwx_m_get(uint32_t size)
{
	struct mbuf *m;
	int class;

	for (class = 0; class < nitems(m_classes); class++)
		if (size <= m_classes[class])
			break;
	if (class == nitems(m_classes)) {
		m = qwx_os_malloc(sizeof(*m), 1);
		if (m == NULL)
			return NULL;
		m->m_buf = qwx_os_dma_alloc(size, 4096, &m->m_paddr, &m->m_handle);
		if (m->m_buf == NULL) {
			qwx_os_free(m, sizeof(*m));
			return NULL;
		}
		m->m_size = size;
		m->m_class = -1;
		return m;
	}
	for (;;) {
		qwx_os_pool_lock();
		m = m_free_list[class];
		if (m)
			m_free_list[class] = m->m_nextpkt;
		qwx_os_pool_unlock();
		if (m || qwx_m_grow(class))
			break;
	}
	return m;
}

/*
 * OpenBSD gets a header and then, when that is not room enough, a cluster. Here the header comes without memory for
 * data until qwx_m_clget() says how much; the few callers that use the header's own room get the smallest buffer.
 */
struct mbuf *
qwx_m_gethdr(void)
{
	struct mbuf *m = qwx_m_get(1);

	if (m) {
		m->m_nextpkt = NULL;
		m->m_data = m->m_buf;
		m->m_len = m->m_pkthdr.len = 0;
		m->m_pkthdr.ph_cookie = NULL;
		m->m_flags = 0;
		m->m_aux[0] = m->m_aux[1] = 0;
	}
	return m;
}

void
qwx_m_clget(struct mbuf *m, uint32_t size)
{
	struct mbuf *big, t;

	if (size <= m->m_size) {
		m->m_flags |= M_EXT;
		return;
	}
	big = qwx_m_get(size);
	if (big == NULL)
		return;		/* no M_EXT: the caller gives up */
	/* swap the memory of the two, and give the small one back */
	t = *m;
	m->m_buf = big->m_buf;
	m->m_paddr = big->m_paddr;
	m->m_size = big->m_size;
	m->m_class = big->m_class;
	m->m_handle = big->m_handle;
	m->m_data = m->m_buf;
	m->m_flags |= M_EXT;
	big->m_buf = t.m_buf;
	big->m_paddr = t.m_paddr;
	big->m_size = t.m_size;
	big->m_class = t.m_class;
	big->m_handle = t.m_handle;
	big->m_flags = 0;
	qwx_m_freem(big);
}

void
qwx_m_freem(struct mbuf *m)
{
	if (m == NULL)
		return;
	if (m->m_class < 0) {
		qwx_os_dma_free(m->m_handle);
		qwx_os_free(m, sizeof(*m));
		return;
	}
	qwx_os_pool_lock();
	if (m->m_flags & M_FREED) {
		qwx_os_pool_unlock();
		printf("qwx: BUG: a buffer is freed twice, from %p\n", __builtin_return_address(0));
		return;
	}
	m->m_flags = M_FREED;
	m->m_nextpkt = m_free_list[m->m_class];
	m_free_list[m->m_class] = m;
	qwx_os_pool_unlock();
}

/* N bytes of room at LOC (the bytes before LOC move towards the front, where the received frame's descriptor was) */
struct mbuf *
qwx_m_makespace(struct mbuf *m, int loc, int n, int *off)
{
	int lead = (int)(m->m_data - m->m_buf);

	if (loc < 0 || n < 0 || loc > m->m_len)
		return NULL;
	if (lead >= n) {
		memmove(m->m_data - n, m->m_data, loc);
		m->m_data -= n;
	} else if (lead + m->m_len + n <= (int)m->m_size) {
		memmove(m->m_data + loc + n, m->m_data + loc, m->m_len - loc);
	} else
		return NULL;
	m->m_len += n;
	m->m_pkthdr.len = m->m_len;
	*off = loc;
	return m;
}

int
qwx_m_copyback(struct mbuf *m, int off, int len, const void *src)
{
	if (off < 0 || len < 0 || (m->m_data - m->m_buf) + off + len > (int)m->m_size)
		return ENOBUFS;
	memcpy(m->m_data + off, src, len);
	if (off + len > m->m_len)
		m->m_len = m->m_pkthdr.len = off + len;
	return 0;
}

/* ---- DMA memory ---- */
struct qwx_dmamem *
qwx_dmamem_alloc(bus_dma_tag_t dmat, bus_size_t size, bus_size_t align)
{
	struct qwx_dmamem *adm = malloc(sizeof(*adm), M_DEVBUF, M_ZERO);

	if (adm == NULL)
		return NULL;
	adm->map = &adm->map_storage;
	adm->kva = qwx_os_dma_alloc(size, align, &adm->map->dm_segs[0].ds_addr, &adm->handle);
	if (adm->kva == NULL) {
		printf("qwx: no contiguous memory for %llu bytes\n", (unsigned long long)size);
		free(adm, M_DEVBUF, sizeof(*adm));
		return NULL;
	}
	adm->size = size;
	adm->map->dm_segs[0].ds_len = adm->map->dm_mapsize = size;
	adm->map->dm_nsegs = 1;
	return adm;
}

void
qwx_dmamem_free(bus_dma_tag_t dmat, struct qwx_dmamem *adm)
{
	if (adm == NULL)
		return;
	qwx_os_dma_free(adm->handle);
	free(adm, M_DEVBUF, sizeof(*adm));
}

/* ---- firmware files: embedded in the kext, read only ---- */
int
qwx_loadfirmware(struct qwx_softc *sc, int type, const char *filename, u_char **data, size_t *len)
{
	char path[80];
	const uint8_t *p;
	int ret;

	if (sc->fw_img[type].data == NULL) {
		snprintf(path, sizeof(path), "%s/%s", sc->hw_params.fw.dir, filename);
		ret = qwx_os_firmware(path, &p, &sc->fw_img[type].size);
		if (ret) {
			printf("%s: firmware %s is not in this driver\n", sc->sc_dev.dv_xname, path);
			return ret;
		}
		sc->fw_img[type].data = (u_char *)(uintptr_t)p;
	}
	*data = sc->fw_img[type].data;
	*len = sc->fw_img[type].size;
	return 0;
}

const char *
qwx_ether_sprintf(const uint8_t *a)
{
	static char buf[4][18];		/* (log lines only; a race garbles one) */
	static unsigned n;
	char *b = buf[n++ & 3];

	snprintf(b, sizeof(buf[0]), "%02x:%02x:%02x:%02x:%02x:%02x", a[0], a[1], a[2], a[3], a[4], a[5]);
	return b;
}

/* ---- timeouts ---- */
void
qwx_timeout_set(struct qwx_softc *sc, struct timeout *to, void (*fn)(void *), void *arg)
{
	to->to_func = fn;
	to->to_arg = arg;
	to->to_due = 0;
	to->to_sc = sc;
	if (!to->to_listed) {
		to->to_listed = 1;
		to->to_next = sc->sc_timeouts;
		sc->sc_timeouts = to;
	}
}

void
qwx_timeout_add_msec(struct timeout *to, uint64_t ms)
{
	to->to_due = qwx_os_uptime_ns() / 1000000 + ms;
	qwx_os_timer_kick(to->to_sc->sc_os, ms);
}

void
qwx_card_timeouts(struct qwx_softc *sc, uint64_t now)
{
	struct timeout *to;
	uint64_t next = 0;

	for (to = sc->sc_timeouts; to; to = to->to_next) {
		if (to->to_due && to->to_due <= now) {
			to->to_due = 0;
			to->to_func(to->to_arg);
		}
	}
	if (sc->sc_running)
		qwx_dp_rx_refill_missing(sc);
	/* A look comes every 100 ms at least. A far longer gap: the machine itself stood still, and the card may have as well */
	if (sc->sc_looked_at && now - sc->sc_looked_at > 1000) {
		sc->sc_tx_done_at += now - sc->sc_looked_at;
		sc->sc_tx_look_at = now + 1000;		/* (nor is a frame lost because it got old meanwhile) */
	}
	sc->sc_looked_at = now;
	/*
	 * The transmit watchdog: frames are waiting and the chip has finished none for five seconds (what Linux gives it
	 * to empty its queues), or ten while it is away from the channel for a scan. A frame nobody acknowledges is
	 * finished too, so this is not a matter of the access point.
	 */
	if (!sc->sc_running || sc->sc_tx_done != sc->sc_tx_done_seen ||
	    (sc->dp.tx_ring[0].queued == 0 && sc->sc_vif.txmgmt.queued == 0)) {
		sc->sc_tx_done_seen = sc->sc_tx_done;
		sc->sc_tx_done_at = now;
		sc->sc_tx_asked = 0;
		/* A frame that later ones have overtaken by ten seconds: only its report was lost. Its place is needed, for the
		 * ring stops where one is taken */
		if (now >= sc->sc_tx_look_at) {
			int n = now < 10000 ? 0 : qwx_card_tx_take_back(sc, sc->sc_tx_done_nth, now - 10000);

			sc->sc_tx_look_at = now + 1000;
			if (n)
				printf("%s: %d sent frames were never reported done\n", sc->sc_dev.dv_xname, n);
			sc->sc_tx_doubt |= n != 0;
		}
	} else if (!sc->sc_tx_asked && sc->sc_joined == 3 && now - sc->sc_tx_done_at > 2500) {
		/* one lost report on a quiet link looks like a card that stands still, but that one reports no other frame either */
		sc->sc_tx_asked = 1;
		qwx_card_tx_null(sc);
	} else if (now - sc->sc_tx_done_at > (sc->scan.state == ATH11K_SCAN_IDLE ? 5000 : 10000)) {
		printf("%s: device timeout: %d data and %d management frames not sent\n", sc->sc_dev.dv_xname,
		    sc->dp.tx_ring[0].queued, sc->sc_vif.txmgmt.queued);
		sc->sc_tx_done_at = now;
		qwx_card_dead(sc);
		qwx_glue_fw_crash(sc->sc_os);
	}
	for (to = sc->sc_timeouts; to; to = to->to_next)
		if (to->to_due && (next == 0 || to->to_due < next))
			next = to->to_due;
	if (next)
		qwx_os_timer_kick(sc->sc_os, next > now ? next - now : 1);
}

/* ---- the card ---- */
static void
qwx_bss_init(struct qwx_softc *sc)
{
	struct ieee80211com *ic = &sc->sc_ic;

	memset(&sc->sc_bss, 0, sizeof(sc->sc_bss));
	sc->sc_bss.peer_id = HAL_INVALID_PEERID;
	sc->sc_bss.ni.ni_chan = &ic->ic_channels[1];
	ic->ic_bss = &sc->sc_bss.ni;
	sc->bss_peer_id = HAL_INVALID_PEERID;
}

/* qwx_init() */
int
qwx_card_up(struct qwx_softc *sc, const uint8_t *mac)
{
	struct ieee80211com *ic = &sc->sc_ic;
	int error;

	ic->ic_softc = sc;
	ic->ic_if.if_softc = sc;
	ic->ic_opmode = IEEE80211_M_STA;
	ic->ic_rtsthreshold = IEEE80211_RTS_MAX;
	ic->ic_lintval = 100;
	ic->ic_dtim_period = 1;
	memset(ic->ic_myaddr, 0, sizeof(ic->ic_myaddr));
	qwx_bss_init(sc);

	sc->fw_mode = ATH11K_FIRMWARE_MODE_NORMAL;
	sc->crypto_mode = ATH11K_CRYPT_MODE_HW;
	sc->frame_mode = ATH11K_HW_TXRX_NATIVE_WIFI;
	ic->ic_state = IEEE80211_S_INIT;
	sc->scan.state = ATH11K_SCAN_IDLE;
	sc->vdev_id_11d_scan = QWX_11D_INVALID_VDEV_ID;
	sc->sc_joined = 0;
	sc->qfullmsk = 0;
	anx_tx_meter_init(&sc->sc_tx_meter, DP_TCL_DATA_RING_SIZE - 1);

	memset(&sc->qrtr_server, 0, sizeof(sc->qrtr_server));
	sc->qrtr_server.node = QRTR_NODE_BCAST;

	/* This flag will be cleared if firmware starts up successfully. */
	set_bit(ATH11K_FLAG_QMI_FAIL, sc->sc_flags);
	clear_bit(ATH11K_FLAG_CRASH_FLUSH, sc->sc_flags);

	error = qwx_core_init(sc);
	if (error) {
		printf("%s: the firmware does not boot (%d)\n", sc->sc_dev.dv_xname, error);
		goto fail;
	}

	/* wait for QRTR init to be done */
	while (sc->qrtr_server.node == QRTR_NODE_BCAST) {
		error = tsleep_nsec(&sc->qrtr_server, 0, "qwxqrtr", SEC_TO_NSEC(5));
		if (error) {
			printf("%s: qrtr init timeout\n", sc->sc_dev.dv_xname);
			goto fail;
		}
	}

	error = qwx_qmi_event_server_arrive(sc);
	if (error)
		goto fail;
	sc->attached = 1;
	if (mac)
		IEEE80211_ADDR_COPY(ic->ic_myaddr, mac);

	error = qwx_mac_start(sc);
	if (error)
		goto fail;
	sc->ops.irq_enable(sc);
	sc->sc_running = 1;
	/* (the country of before a restart, or the user's) */
	if (sc->user_alpha2[0] != 0 || sc->new_alpha2[0] != 0)
		sc->set_cc_pending = 1;
	qwx_card_reg_update(sc);
	return 0;
fail:
	qwx_card_down(sc);
	return error ? error : EIO;
}

/* qwx_stop() */
void
qwx_card_down(struct qwx_softc *sc)
{
	struct timeout *to;

	if (sc->sc_running) {
		qwx_card_leave(sc);
		if (sc->scan.state == ATH11K_SCAN_RUNNING)
			qwx_scan_abort(sc);
	}
	sc->sc_running = 0;
	timeout_del(&sc->mon_reap_timer);
	qwx_dp_stop_shadow_timers(sc);
	qwx_ce_stop_shadow_timers(sc);

	qwx_free_peers(sc);
	sc->bss_peer_id = HAL_INVALID_PEERID;
	sc->scan.state = ATH11K_SCAN_IDLE;
	sc->vdev_id_11d_scan = QWX_11D_INVALID_VDEV_ID;
	sc->pdevs_active = 0;
	sc->set_cc_pending = 0;

	/* free some DMA allocations and power off hardware */
	qwx_core_deinit(sc);
	qwx_vif_purge(sc);
	memset(&sc->sc_vif.txmgmt.cur, 0, sizeof(sc->sc_vif.txmgmt.cur));
	sc->sc_vif.txmgmt.queued = 0;
	sc->sc_tx_doubt = sc->sc_tx_asked = 0;
	for (to = sc->sc_timeouts; to; to = to->to_next)
		to->to_due = 0;
}

/* no more commands to this firmware, whose answers would be waited for in vain: until the next qwx_card_up() */
void
qwx_card_dead(struct qwx_softc *sc)
{
	set_bit(ATH11K_FLAG_CRASH_FLUSH, sc->sc_flags);
}

int qwx_card_is_dead(struct qwx_softc *sc) { return test_bit(ATH11K_FLAG_CRASH_FLUSH, sc->sc_flags) != 0; }
uint64_t qwx_card_tx_errors(struct qwx_softc *sc) { return sc->sc_ic.ic_if.if_oerrors; }

void
qwx_card_set_country(struct qwx_softc *sc, const char cc[2])
{
	if (cc[0] == '0' && cc[1] == '0') {
		if (sc->user_alpha2[0] == 0)
			return;
		memset(sc->user_alpha2, 0, sizeof(sc->user_alpha2));
		/* the world's rules until the firmware has found out again */
		memcpy(sc->new_alpha2, "00", 3);
		if (sc->state_11d == ATH11K_11D_IDLE)
			sc->state_11d = ATH11K_11D_PREPARING;
	} else {
		if (memcmp(sc->user_alpha2, cc, 2) == 0)
			return;
		memcpy(sc->user_alpha2, cc, 2);
		sc->user_alpha2[2] = '\0';
	}
	sc->set_cc_pending = 1;
}

/* qwx_set_cc_task(), and ath11k's ath11k_reg_notifier() and channel_update_work */
void
qwx_card_reg_update(struct qwx_softc *sc)
{
	const uint8_t *cc = sc->user_alpha2[0] ? sc->user_alpha2 : sc->new_alpha2;

	if (!sc->sc_running || test_bit(ATH11K_FLAG_CRASH_FLUSH, sc->sc_flags))
		return;
	if (sc->set_cc_pending) {
		struct wmi_set_current_country_params param = {};

		sc->set_cc_pending = 0;
		if (sc->user_alpha2[0] && sc->vdev_id_11d_scan != QWX_11D_INVALID_VDEV_ID &&
		    qwx_wmi_send_11d_scan_stop_cmd(sc, sc->vdev_id_11d_scan, 0) == 0) {
			sc->vdev_id_11d_scan = QWX_11D_INVALID_VDEV_ID;
			sc->state_11d = ATH11K_11D_IDLE;
		}
		memcpy(&param.alpha2, cc, 2);
		if (sc->hw_params.current_cc_support &&
		    qwx_wmi_send_set_current_country_cmd(sc, 0, &param) == 0) {
			/* its rules come as an event (or not, when these are the ones it has) */
			if (!sc->chan_list_pending)
				tsleep_nsec(&sc->chan_list_pending, 0, "qwxcc", MSEC_TO_NSEC(500));
		}
	}
	if (sc->chan_list_pending) {
		sc->chan_list_pending = 0;
		qwx_reg_update_chan_list(sc, 0);
	}
}

/* as ath11k_mac_update_vif_chan(): an interface that is up is restarted on the new channel, and put up again */
int
qwx_card_switch(struct qwx_softc *sc, uint8_t channel)
{
	struct ieee80211_node *ni = &sc->sc_bss.ni;
	struct qwx_vif *arvif = &sc->sc_vif;
	int error;

	if (!sc->sc_running || sc->sc_joined != 3)
		return ENXIO;
	if (!qwx_card_channel_ok(sc, channel))
		return EINVAL;
	ni->ni_chan = &sc->sc_ic.ic_channels[channel];
	error = qwx_mac_vdev_restart(sc, arvif, 0);
	if (error == 0)
		error = qwx_wmi_vdev_up(sc, arvif->vdev_id, 0, arvif->aid, arvif->bssid, NULL, 0, 0);
	if (error)
		return error;
	qwx_recalculate_mgmt_rate(sc, ni, arvif->vdev_id, 0);
	arvif->txpower = ni->ni_chan->ic_power;
	return qwx_mac_txpower_recalc(sc, &sc->pdevs[0]);
}

int
qwx_card_bss(struct qwx_softc *sc, const struct qwx_bss_params *p)
{
	struct qwx_bss_params *now = &sc->bss_params;
	uint32_t vdev = sc->sc_vif.vdev_id;
	int error = 0;

	if (!sc->sc_running || sc->sc_joined != 3)
		return ENXIO;
	if (p->short_slot != now->short_slot)
		error |= qwx_wmi_vdev_set_param_cmd(sc, vdev, 0, WMI_VDEV_PARAM_SLOT_TIME,
		    p->short_slot ? WMI_VDEV_SLOT_TIME_SHORT : WMI_VDEV_SLOT_TIME_LONG);
	if (p->short_preamble != now->short_preamble)
		error |= qwx_wmi_vdev_set_param_cmd(sc, vdev, 0, WMI_VDEV_PARAM_PREAMBLE,
		    p->short_preamble ? WMI_VDEV_PREAMBLE_SHORT : WMI_VDEV_PREAMBLE_LONG);
	if (p->protection != now->protection)
		error |= qwx_wmi_vdev_set_param_cmd(sc, vdev, 0, WMI_VDEV_PARAM_PROTECTION_MODE, p->protection);
	if (p->dtim_period && p->dtim_period != now->dtim_period)
		error |= qwx_wmi_vdev_set_param_cmd(sc, vdev, 0, WMI_VDEV_PARAM_DTIM_PERIOD, p->dtim_period);
	if (error)
		return EIO;
	*now = *p;
	return 0;
}

int
qwx_card_scan(struct qwx_softc *sc, const uint8_t *ssid, uint8_t ssid_len, const uint8_t *chans, int nchans,
    int passive)
{
	struct ieee80211com *ic = &sc->sc_ic;
	int i;

	if (!sc->sc_running)
		return ENXIO;
	qwx_card_reg_update(sc);
	if (ssid_len > sizeof(ic->ic_des_essid))
		return EINVAL;
	ic->ic_des_esslen = ssid_len;
	memcpy(ic->ic_des_essid, ssid, ssid_len);
	sc->scan_passive = passive;
	sc->scan_subset = nchans > 0;
	memset(sc->scan_chans, 0, sizeof(sc->scan_chans));
	for (i = 0; i < nchans; i++)
		setbit(sc->scan_chans, chans[i]);
	/*
	 * The supported rates, which every probe request has to have (IEEE 802.11 9.3.3.9) and an access point may ignore
	 * one without. Whether the firmware adds them is not known: ath11k hands it the band's, so the caller scans one band at
	 * a time.
	 */
	sc->scan_ie_len = 0;
	if (!passive && nchans > 0) {
		static const uint8_t ghz2[] = { 1, 8, 2, 4, 11, 22, 12, 18, 24, 36, 50, 4, 48, 72, 96, 108 };
		static const uint8_t ghz5[] = { 1, 8, 12, 18, 24, 36, 48, 72, 96, 108 };

		if (chans[0] <= 14) {
			memcpy(sc->scan_ie, ghz2, sizeof(ghz2));
			sc->scan_ie_len = sizeof(ghz2);
		} else {
			memcpy(sc->scan_ie, ghz5, sizeof(ghz5));
			sc->scan_ie_len = sizeof(ghz5);
		}
	}
	return qwx_scan(sc, 0);
}

void
qwx_card_scan_abort(struct qwx_softc *sc)
{
	if (sc->sc_running && sc->scan.state == ATH11K_SCAN_RUNNING)
		qwx_scan_abort(sc);
}

int
qwx_card_auth(struct qwx_softc *sc, const struct qwx_join *j)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct ieee80211_node *ni = &sc->sc_bss.ni;
	int error, i;

	if (!sc->sc_running)
		return ENXIO;
	if (sc->sc_joined)
		qwx_card_leave(sc);
	if (!qwx_card_channel_ok(sc, j->channel))
		return EINVAL;
	qwx_bss_init(sc);
	IEEE80211_ADDR_COPY(ni->ni_macaddr, j->bssid);
	IEEE80211_ADDR_COPY(ni->ni_bssid, j->bssid);
	ni->ni_chan = &ic->ic_channels[j->channel];
	ni->ni_intval = j->beacon_interval;
	ni->ni_capinfo = j->capinfo;
	for (i = 0; i < j->nrates && i < IEEE80211_RATE_MAXSIZE; i++) {
		uint8_t rate = j->rates[i] & IEEE80211_RATE_VAL;

		ni->ni_rates.rs_rates[i] = j->rates[i];
		ni->ni_rates.rs_nrates++;
		if (rate != 2 && rate != 4 && rate != 11 && rate != 22)
			ni->ni_flags |= IEEE80211_NODE_ERP;
	}
	if (j->rsn) {
		ic->ic_flags |= IEEE80211_F_RSNON;
		ni->ni_rsnprotos = IEEE80211_PROTO_RSN;
	} else
		ic->ic_flags &= ~IEEE80211_F_RSNON;
	if (j->pmf)
		ni->ni_flags |= IEEE80211_NODE_MFP;	/* the interface's start and the peer's association say so */
	ic->ic_curmode = IEEE80211_IS_CHAN_5GHZ(ni->ni_chan) ? IEEE80211_MODE_11A :
	    ni->ni_flags & IEEE80211_NODE_ERP ? IEEE80211_MODE_11G : IEEE80211_MODE_11B;

	sc->sc_join_bss = j->bss;
	sc->sc_joined = 1;
	ic->ic_state = IEEE80211_S_AUTH;
	error = qwx_auth(sc);
	if (error)
		qwx_card_leave(sc);
	return error;
}

int
qwx_card_assoc(struct qwx_softc *sc)
{
	int error;

	if (!sc->sc_running || sc->sc_joined != 1)
		return ENXIO;
	error = qwx_assoc(sc);
	if (error == 0) {
		sc->sc_joined = 2;
		sc->sc_ic.ic_state = IEEE80211_S_ASSOC;
	}
	return error;
}

int
qwx_card_run(struct qwx_softc *sc, uint16_t aid)
{
	int error;

	if (!sc->sc_running || sc->sc_joined != 2)
		return ENXIO;
	sc->sc_bss.ni.ni_associd = IEEE80211_AID(aid);
	sc->sc_vif.aid = IEEE80211_AID(aid);
	error = qwx_run(sc);
	if (error == 0) {
		struct qwx_bss_params p = sc->sc_join_bss;

		sc->sc_joined = 3;
		sc->sc_ic.ic_state = IEEE80211_S_RUN;
		/* (all of them: the interface keeps what the last network had) */
		memset(&sc->bss_params, 0xff, sizeof(sc->bss_params));
		qwx_card_bss(sc, &p);
	}
	return error;
}

void
qwx_card_leave(struct qwx_softc *sc)
{
	if (sc->sc_joined == 0)
		return;
	if (!test_bit(ATH11K_FLAG_CRASH_FLUSH, sc->sc_flags)) {
		if (sc->sc_joined == 3)
			qwx_run_stop(sc);
		/* (qwx_deauth() finds the AP by this id, which qwx_assoc() sets) */
		sc->bss_peer_id = sc->sc_bss.peer_id;
		if (sc->sc_bss.peer_id == HAL_INVALID_PEERID && sc->num_started_vdevs > 0)
			qwx_mac_vdev_stop(sc, &sc->sc_vif, 0);
		else
			qwx_deauth(sc);
	}
	qwx_free_peers(sc);
	sc->sc_joined = 0;
	sc->sc_ic.ic_state = IEEE80211_S_INIT;
	sc->sc_ic.ic_flags &= ~IEEE80211_F_RSNON;
	qwx_bss_init(sc);
}

int
qwx_card_key(struct qwx_softc *sc, int pairwise, uint8_t index, const uint8_t *key, uint8_t len)
{
	struct dp_tx_ring *tx_ring = &sc->dp.tx_ring[0];
	struct ieee80211_key k;
	int i;

	if (!sc->sc_running || sc->sc_joined != 3)
		return ENXIO;
	if (index > WMI_MAX_KEY_INDEX || len > sizeof(k.k_key))
		return EINVAL;
	/* what was queued before the key (the handshake's last message) goes out before it */
	for (i = 0; pairwise && i < 10 && tx_ring->queued > 0; i++)
		tsleep_nsec(&tx_ring->queued, 0, "qwxtxq", MSEC_TO_NSEC(20));
	memset(&k, 0, sizeof(k));
	k.k_id = index;
	k.k_cipher = IEEE80211_CIPHER_CCMP;
	k.k_len = len;
	k.k_flags = pairwise ? IEEE80211_KEY_TX : IEEE80211_KEY_GROUP;
	memcpy(k.k_key, key, len);
	i = qwx_add_sta_key(sc, &sc->sc_bss.ni, &k);
	memset_s(&k, sizeof(k), 0, sizeof(k));
	return i;
}

static struct mbuf *
qwx_frame(const uint8_t *hdr, size_t hdrlen, const uint8_t *body, size_t bodylen)
{
	struct mbuf *m;

	if (hdrlen + bodylen > MCLBYTES)
		return NULL;
	m = m_gethdr(M_DONTWAIT, MT_DATA);
	if (m == NULL)
		return NULL;
	MCLGET(m, M_DONTWAIT);
	memcpy(m->m_data, hdr, hdrlen);
	memcpy(m->m_data + hdrlen, body, bodylen);
	m->m_len = m->m_pkthdr.len = (int)(hdrlen + bodylen);
	return m;
}

int
qwx_card_tx_mgmt(struct qwx_softc *sc, const uint8_t *frame, size_t len)
{
	struct mbuf *m;

	if (!sc->sc_running)
		return ENXIO;
	m = qwx_frame(frame, len, NULL, 0);
	if (m == NULL)
		return ENOBUFS;
	return qwx_mac_mgmt_tx_wmi(sc, &sc->sc_vif, 0, &sc->sc_bss.ni, m);
}

int
qwx_card_tx_data(struct qwx_softc *sc, const uint8_t *hdr, size_t hdrlen, const uint8_t *body, size_t bodylen)
{
	struct mbuf *m;
	int queued = sc->dp.tx_ring[0].queued;

	if (!sc->sc_running || sc->sc_joined != 3)
		return ENXIO;
	if (sc->qfullmsk & 1)
		return ENOSPC;
	/* as much in the card as is good (tx_meter.h); answers to keys (EAPOL) and empty frames may go all the same */
	if (bodylen >= 2 && !(body[0] == 0x88 && body[1] == 0x8e) && queued >= (int)sc->sc_tx_meter.limit)
		return ENOSPC;
	if (queued == 0)
		anx_tx_meter_begin(&sc->sc_tx_meter, qwx_os_uptime_ns() / 1000000);
	m = qwx_frame(hdr, hdrlen, body, bodylen);
	if (m == NULL)
		return ENOBUFS;
	return qwx_dp_tx(sc, &sc->sc_vif, 0, &sc->sc_bss.ni, m);
}

/* data frames the card has not reported yet */
int
qwx_card_tx_waiting(struct qwx_softc *sc)
{
	return sc->sc_running && sc->sc_joined == 3 ? sc->dp.tx_ring[0].queued : 0;
}

int
qwx_card_mgmt_waiting(struct qwx_softc *sc)
{
	return sc->sc_running && sc->sc_joined ? sc->sc_vif.txmgmt.queued : 0;
}

/* the number of the next data frame, and how many of the frames before number MARK have not been reported */
uint32_t qwx_card_tx_mark(struct qwx_softc *sc) { return sc->sc_tx_nth + 1; }

int
qwx_card_tx_before(struct qwx_softc *sc, uint32_t mark)
{
	struct dp_tx_ring *r = &sc->dp.tx_ring[0];
	int i, n = 0;

	for (i = 0; qwx_card_tx_waiting(sc) && i < sc->hw_params.tx_ring_size; i++)
		n += r->data[i].m != NULL && (int32_t)(r->data[i].nth - mark) < 0;
	return n;
}

/* frames before number MARK, given to the card before AT, are done: their reports were lost. How many */
int
qwx_card_tx_take_back(struct qwx_softc *sc, uint32_t mark, uint64_t at)
{
	struct dp_tx_ring *r = &sc->dp.tx_ring[0];
	uint32_t done = sc->sc_tx_done;
	int i, n = 0;

	for (i = 0; qwx_card_tx_waiting(sc) && i < sc->hw_params.tx_ring_size; i++)
		if (r->data[i].m != NULL && (int32_t)(r->data[i].nth - mark) < 0 && r->data[i].at < at) {
			qwx_dp_tx_free_txbuf(sc, i, r);
			n++;
		}
	sc->sc_tx_done = done;			/* the watchdog counts what the card says */
	if (n && r->queued < sc->hw_params.tx_ring_size - 1 && sc->qfullmsk & 1) {
		sc->qfullmsk &= ~1;
		if (sc->qfullmsk == 0)
			qwx_glue_tx_done(sc->sc_os);
	}
	return n;
}

/* has the watchdog taken frames back since the last call with 0? */
int
qwx_card_tx_doubt(struct qwx_softc *sc, int keep)
{
	int was = sc->sc_tx_doubt;

	if (!keep)
		sc->sc_tx_doubt = 0;
	return was;
}

/* the firmware is to throw away the data frames it has: the 16 TIDs, and the one of frames without */
int
qwx_card_tx_flush(struct qwx_softc *sc)
{
	if (!qwx_card_tx_waiting(sc) && !sc->sc_tx_doubt)
		return 0;
	return qwx_wmi_send_peer_flush_tids_cmd(sc, sc->sc_bss.ni.ni_macaddr, sc->sc_vif.vdev_id, 0, 0x1ffff);
}

/* a data frame without data, to the access point: never encrypted */
int
qwx_card_tx_null(struct qwx_softc *sc)
{
	struct ieee80211_frame wh;

	memset(&wh, 0, sizeof(wh));
	wh.i_fc[0] = 0x48;
	wh.i_fc[1] = 0x01;
	IEEE80211_ADDR_COPY(wh.i_addr1, sc->sc_bss.ni.ni_macaddr);
	IEEE80211_ADDR_COPY(wh.i_addr2, sc->mac_addr);
	IEEE80211_ADDR_COPY(wh.i_addr3, sc->sc_bss.ni.ni_macaddr);
	return qwx_card_tx_data(sc, (const uint8_t *)&wh, sizeof(wh), NULL, 0);
}

const uint8_t *qwx_card_mac(struct qwx_softc *sc) { return sc->mac_addr; }
const char *qwx_card_name(struct qwx_softc *sc) { return sc->hw_params.name; }
uint32_t qwx_card_fwver(struct qwx_softc *sc) { return sc->qmi_target.fw_version; }

void
qwx_card_counts(struct qwx_softc *sc, struct qwx_counts *c, int anew)
{
	if (c)
		*c = sc->sc_counts;
	if (anew)
		memset(&sc->sc_counts, 0, sizeof sc->sc_counts);
}

int
qwx_card_has_5ghz(struct qwx_softc *sc)
{
	return IEEE80211_IS_CHAN_5GHZ(&sc->sc_ic.ic_channels[36]);
}

int
qwx_card_channel_ok(struct qwx_softc *sc, uint8_t ieee)
{
	return ieee > 0 && sc->sc_ic.ic_channels[ieee].ic_flags != 0;
}

int qwx_card_rssi(struct qwx_softc *sc) { return sc->sc_bss.ni.ni_rssi; }

int
qwx_card_tx_rate(struct qwx_softc *sc)
{
	struct ieee80211_node *ni = &sc->sc_bss.ni;

	return ni->ni_txrate < ni->ni_rates.rs_nrates ?
	    (ni->ni_rates.rs_rates[ni->ni_txrate] & IEEE80211_RATE_VAL) * 500 : 0;
}

/* the frame an mbuf from qwx_glue_data_rx() holds, and giving the mbuf back */
uint8_t *qwx_frame_data(struct mbuf *m, int *len) { *len = m->m_len; return m->m_data; }
const uint8_t *qwx_frame_iv(struct mbuf *m) { return m->m_aux[1] ? (const uint8_t *)&m->m_aux[0] : NULL; }
void qwx_frame_set_next(struct mbuf *m, struct mbuf *n) { m->m_nextpkt = n; }
struct mbuf *qwx_frame_next(struct mbuf *m) { return m->m_nextpkt; }
void qwx_frame_note(struct mbuf *m, uint64_t v) { m->m_pkthdr.ph_cookie = (void *)(uintptr_t)v; }
uint64_t qwx_frame_noted(struct mbuf *m) { return (uint64_t)(uintptr_t)m->m_pkthdr.ph_cookie; }
void qwx_frame_free(struct mbuf *m) { qwx_m_freem(m); }
