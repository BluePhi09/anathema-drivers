/*
 * ath9k_hal_glue.c: ath9k_hal.h on Atheros's hardware layer. The order of the calls follows FreeBSD's if_ath.c, if_ath_tx_edma.c and
 * if_ath_rx_edma.c (BSD-2-Clause, Copyright (c) 2002-2009 Sam Leffler, Copyright (c) 2012 Adrian Chadd), without their code.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "opt_ah.h"
#include "ah.h"
#include <net80211/_ieee80211.h>
#include <net80211/ieee80211_regdomain.h>
#include "ah_internal.h"
#include "ah_desc.h"
#include "ah_devid.h"
#include "ar9300/ar9300.h"
#include "ath9k_hal.h"

#define CHANNELS_MAX 160
#define WORLD_DOMAIN 0x6a	/* WORA_WORLD */
#define TX_POWER_MAX 63		/* half dBm: "as much as the card's own tables allow". 0 would be taken literally */

struct a9k_hal {
	struct ath_hal *ah;
	void *os;
	struct ieee80211_channel chan[CHANNELS_MAX], *cur;
	int nchan, queue_of[A9K_QUEUES];
	uint32_t ints;
	HAL_NODE_STATS stats;
};

void ath_hal_printf(struct ath_hal *ah, const char *f, ...)
{
	va_list ap;
	(void)ah;
	va_start(ap, f);
	a9k_os_vlog("hal", f, ap);
	va_end(ap);
}
void *ath_hal_malloc(size_t n) { return a9k_os_zalloc(n); }
void ath_hal_free(void *p) { a9k_os_free(p); }
u_int32_t ath_hal_reg_read(struct ath_hal *ah, u_int reg) { return a9k_os_read32(ah->ah_sh, reg); }
void ath_hal_reg_write(struct ath_hal *ah, u_int reg, u_int32_t v) { a9k_os_write32(ah->ah_sh, reg, v); }

static uint32_t cap(struct a9k_hal *h, HAL_CAPABILITY_TYPE t, uint32_t which)
{
	uint32_t v = 0;
	return ath_hal_getcapability(h->ah, t, which, &v) == HAL_OK ? v : 0;
}

int a9k_hal_attach(struct a9k_hal **out, void *os, uint16_t device, struct a9k_info *in)
{
	struct a9k_hal *h = a9k_os_zalloc(sizeof *h);
	HAL_OPS_CONFIG cfg;
	HAL_STATUS st = HAL_OK;
	*out = NULL;
	if (!h)
		return -12;
	memset(&cfg, 0, sizeof cfg);
	cfg.ah_dma_beacon_response_time = 2;
	cfg.ah_sw_beacon_response_time = 10;
	cfg.ah_additional_swba_backoff = 0;
	cfg.ah_force_full_reset = 0;
	cfg.ath_hal_mfp_support = HAL_MFP_PASSTHRU;	/* its cipher is for data: protected management frames are sealed and opened by the station code */
	h->os = os;
	h->ah = ath_hal_attach(device, h, 0, os, NULL, &cfg, &st);
	if (!h->ah) {
		a9k_os_free(h);
		return st ? -(int)st - 1000 : -1000;
	}
	/* Without calibration the layer goes on with a template: an address that every such card shares, and unknown power. Not with us */
	if (AH9300(h->ah)->calibration_data_source == calibration_data_none) {
		a9k_hal_detach(h);
		return -1003;
	}
	/* the system gives this card one message interrupt and no line */
	h->ah->ah_config.ath_hal_enable_msi = 1;
	memset(in, 0, sizeof *in);
	h->ah->ah_getMacAddress(h->ah, in->mac);
	in->mac_version = h->ah->ah_macVersion;
	in->mac_revision = h->ah->ah_macRev;
	in->tx_chains = (uint8_t)cap(h, HAL_CAP_TX_CHAINMASK, 0);
	in->rx_chains = (uint8_t)cap(h, HAL_CAP_RX_CHAINMASK, 0);
	in->ht = ath_hal_getcapability(h->ah, HAL_CAP_HT, 0, NULL) == HAL_OK;
	in->ht20_sgi = ath_hal_getcapability(h->ah, HAL_CAP_HT20_SGI, 0, NULL) == HAL_OK;
	in->rx_stbc = ath_hal_getcapability(h->ah, HAL_CAP_RX_STBC, 0, NULL) == HAL_OK;
	in->tx_stbc = ath_hal_getcapability(h->ah, HAL_CAP_TX_STBC, 0, NULL) == HAL_OK;
	in->rts_delims = (cap(h, HAL_CAP_ENTERPRISE_MODE, 0) & AH_ENT_RTSCTS_DELIM_WAR) != 0;
	in->rx_depth[0] = (uint16_t)cap(h, HAL_CAP_RXFIFODEPTH, HAL_RX_QUEUE_HP);
	in->rx_depth[1] = (uint16_t)cap(h, HAL_CAP_RXFIFODEPTH, HAL_RX_QUEUE_LP);
	in->keys = (uint16_t)h->ah->ah_getKeyCacheSize(h->ah);
	if (cap(h, HAL_CAP_RXSTATUSLEN, 0) != A9K_RX_HEAD || cap(h, HAL_CAP_TXSTATUSLEN, 0) != A9K_TS_ENTRY ||
	    cap(h, HAL_CAP_TXDESCLEN, 0) > A9K_DESC_STRIDE || !in->tx_chains || !in->rx_chains || in->keys < A9K_KEYS_MIN) {
		a9k_hal_detach(h);
		return -1001;		/* not the family this driver knows */
	}
	for (unsigned i = 0; i < in->keys; i++)
		h->ah->ah_resetKeyCacheEntry(h->ah, (uint16_t)i);
	for (int i = 0; i < A9K_QUEUES; i++)
		h->queue_of[i] = -1;
	/* a domain or country the layer's list doesn't have (it is older than many cards): the same as for "the whole world", where
	 * channels 12 and 13 and all of 5 GHz are only listened to until an access point is heard */
	if ((ath_hal_init_channels(h->ah, h->chan, CHANNELS_MAX, &h->nchan, HAL_MODE_ALL, CTRY_DEFAULT, SKU_NONE, AH_TRUE) != HAL_OK || h->nchan <= 0) &&
	    (ath_hal_init_channels(h->ah, h->chan, CHANNELS_MAX, &h->nchan, HAL_MODE_ALL, CTRY_DEFAULT, WORLD_DOMAIN, AH_TRUE) != HAL_OK || h->nchan <= 0)) {
		a9k_hal_detach(h);
		return -1002;
	}
	*out = h;
	return 0;
}
void a9k_hal_detach(struct a9k_hal *h) { h->ah->ah_detach(h->ah); a9k_os_free(h); }

int a9k_hal_channels(struct a9k_hal *h, struct a9k_channel *c, int max)
{
	int n = 0;
	for (int i = 0; i < h->nchan; i++) {
		const struct ieee80211_channel *a = &h->chan[i];
		int j;
		if (a->ic_flags & (IEEE80211_CHAN_HALF | IEEE80211_CHAN_QUARTER | IEEE80211_CHAN_TURBO))
			continue;
		for (j = 0; j < n && c[j].freq != a->ic_freq; j++)
			;
		if (j == n) {
			if (n == max)
				break;
			memset(&c[n++], 0, sizeof *c);
			c[j].freq = a->ic_freq;
			c[j].max_dbm = a->ic_maxregpower;
		}
		c[j].passive |= !!(a->ic_flags & IEEE80211_CHAN_PASSIVE);
		c[j].radar |= !!(a->ic_flags & IEEE80211_CHAN_DFS);
		c[j].ht20 |= !!(a->ic_flags & IEEE80211_CHAN_HT20);
		c[j].ht40_up |= !!(a->ic_flags & IEEE80211_CHAN_HT40U);
		c[j].ht40_down |= !!(a->ic_flags & IEEE80211_CHAN_HT40D);
		if (a->ic_maxregpower < c[j].max_dbm)
			c[j].max_dbm = a->ic_maxregpower;
	}
	return n;
}

static struct ieee80211_channel *find(struct a9k_hal *h, uint16_t freq, bool ht, int ht40)
{
	const uint32_t want = !ht ? 0 : ht40 > 0 ? IEEE80211_CHAN_HT40U : ht40 < 0 ? IEEE80211_CHAN_HT40D : IEEE80211_CHAN_HT20;
	struct ieee80211_channel *best = NULL;
	for (int i = 0; i < h->nchan; i++) {
		struct ieee80211_channel *c = &h->chan[i];
		if (c->ic_freq != freq || (c->ic_flags & IEEE80211_CHAN_HT) != want ||
		    (c->ic_flags & (IEEE80211_CHAN_HALF | IEEE80211_CHAN_QUARTER | IEEE80211_CHAN_TURBO)))
			continue;
		if (!best || (c->ic_flags & (IEEE80211_CHAN_DYN | IEEE80211_CHAN_OFDM)))	/* g before b */
			best = c;
	}
	return best;
}

int a9k_hal_reset(struct a9k_hal *h, uint16_t freq, bool ht, int ht40, bool only_channel)
{
	struct ieee80211_channel *c = find(h, freq, ht, ht40);
	HAL_STATUS st = HAL_OK;
	if (!c && ht40)
		c = find(h, freq, ht, 0);
	if (!c)
		c = find(h, freq, false, 0);
	if (!c)
		return -22;
	h->ah->ah_setPowerMode(h->ah, HAL_PM_AWAKE, AH_TRUE);
	if (!h->ah->ah_reset(h->ah, HAL_M_STA, c, only_channel && h->cur, HAL_RESET_NORMAL, &st)) {
		h->cur = NULL;
		return st ? -(int)st - 1000 : -1000;
	}
	h->cur = c;
	return 0;
}
void a9k_hal_mac(struct a9k_hal *h, const uint8_t *mac) { h->ah->ah_setMacAddress(h->ah, mac); }
void a9k_hal_off(struct a9k_hal *h) { h->ah->ah_phyDisable(h->ah); h->ah->ah_disable(h->ah); h->cur = NULL; }
void a9k_hal_power_limit(struct a9k_hal *h, int half_dbm) { h->ah->ah_setTxPowerLimit(h->ah, (uint32_t)(half_dbm < 0 ? 0 : half_dbm > TX_POWER_MAX ? TX_POWER_MAX : half_dbm)); }

void a9k_hal_status_ring(struct a9k_hal *h, void *p, uint32_t bus, uint16_t entries) { h->ah->ah_setupTxStatusRing(h->ah, p, bus, entries); }

int a9k_hal_queue(struct a9k_hal *h, int ac)
{
	static const uint8_t subtype[A9K_QUEUES] = { [A9K_AC_BK] = HAL_WME_AC_BK, [A9K_AC_BE] = HAL_WME_AC_BE, [A9K_AC_VI] = HAL_WME_AC_VI, [A9K_AC_VO] = HAL_WME_AC_VO };
	HAL_TXQ_INFO qi;
	if (h->queue_of[ac] >= 0)
		return h->queue_of[ac];
	memset(&qi, 0, sizeof qi);
	qi.tqi_subtype = subtype[ac];
	qi.tqi_aifs = qi.tqi_cwmin = qi.tqi_cwmax = HAL_TXQ_USEDEFAULT;
	qi.tqi_qflags = HAL_TXQ_TXEOLINT_ENABLE | HAL_TXQ_TXOKINT_ENABLE;
	return h->queue_of[ac] = h->ah->ah_setupTxQueue(h->ah, HAL_TX_QUEUE_DATA, &qi);
}
bool a9k_hal_queue_set(struct a9k_hal *h, int q, int aifs, int cw_min, int cw_max, int txop_us)
{
	HAL_TXQ_INFO qi;
	if (!h->ah->ah_getTxQueueProps(h->ah, q, &qi))
		return false;
	qi.tqi_aifs = (uint32_t)aifs;
	qi.tqi_cwmin = (uint32_t)cw_min;
	qi.tqi_cwmax = (uint32_t)cw_max;
	qi.tqi_burstTime = (uint32_t)txop_us;
	return h->ah->ah_setTxQueueProps(h->ah, q, &qi) && h->ah->ah_resetTxQueue(h->ah, (u_int)q);
}

void a9k_hal_tx_desc(struct a9k_hal *h, void *d, void *first, const struct a9k_frame *f, const struct a9k_series *s)
{
	struct ath_hal *ah = h->ah;
	HAL_DMA_ADDR addr[4] = { f->buf };
	uint32_t len[4] = { f->buf_len };
	const HAL_PKT_TYPE type = f->type == A9K_FRAME_PSPOLL ? HAL_PKT_TYPE_PSPOLL : f->type == A9K_FRAME_PROBE_RESP ? HAL_PKT_TYPE_PROBE_RESP : HAL_PKT_TYPE_NORMAL;
	bool rts = false;
	u_int flags = HAL_TXDESC_INTREQ | HAL_TXDESC_CLRDMASK | (f->noack ? HAL_TXDESC_NOACK : 0);
	for (int i = 0; i < 4; i++)
		rts |= s[i].tries && s[i].rts;
	if (rts)
		flags |= HAL_TXDESC_RTSENA;
	memset(d, 0, A9K_DESC_STRIDE);
	ah->ah_setupTxDesc(ah, d, f->air_len, 0, type, TX_POWER_MAX, s[0].code, s[0].tries, f->key == A9K_NO_KEY ? HAL_TXKEYIX_INVALID : (u_int)f->key, 0, flags,
			   f->rts_code, 0, 0, 0, 0);
	if (d == first) {
		HAL_11N_RATE_SERIES r[4];
		memset(r, 0, sizeof r);
		for (int i = 0; i < 4; i++) {
			if (!s[i].tries)
				continue;
			r[i].Tries = s[i].tries;
			r[i].Rate = s[i].code;
			r[i].PktDuration = s[i].us;
			r[i].ChSel = AH_PRIVATE(ah)->ah_caps.halTxChainMask;
			r[i].tx_power_cap = TX_POWER_MAX;
			r[i].RateFlags = (s[i].rts ? HAL_RATESERIES_RTS_CTS : 0) | (s[i].ht40 ? HAL_RATESERIES_2040 : 0) | (s[i].sgi ? HAL_RATESERIES_HALFGI : 0) |
					 (s[i].stbc ? HAL_RATESERIES_STBC : 0);
		}
		ah->ah_set11nRateScenario(ah, d, f->type != A9K_FRAME_PSPOLL, f->rts_code, r, 4, flags);
	}
	/* a descriptor without a pointer to the next one ends the chain; tx_link() is called before tx_put() */
	ah->ah_setTxDescLink(ah, d, 0);
	ah->ah_fillTxDesc(ah, d, addr, len, f->id, f->queue, AH_TRUE, AH_TRUE, first);
	if (f->place == A9K_AGGR_NONE)
		ah->ah_clr11nAggr(ah, d);
	else if (f->place == A9K_AGGR_LAST)
		ah->ah_set11nAggrLast(ah, d);
	else {
		ah->ah_set11nAggrMiddle(ah, d, f->delims);
		if (f->place == A9K_AGGR_FIRST)
			ah->ah_set11nAggrFirst(ah, d, f->aggr_len, f->delims);
	}
}
void a9k_hal_tx_link(struct a9k_hal *h, void *d, uint32_t next) { h->ah->ah_setTxDescLink(h->ah, d, next); }
void a9k_hal_tx_put(struct a9k_hal *h, int q, uint32_t desc) { h->ah->ah_setTxDP(h->ah, (u_int)q, desc); }

int a9k_hal_tx_report(struct a9k_hal *h, struct a9k_tx_report *r)
{
	struct ath_tx_status ts;
	HAL_STATUS st;
	memset(&ts, 0, sizeof ts);
	st = h->ah->ah_procTxDesc(h->ah, NULL, &ts);
	if (st == HAL_EINPROGRESS)
		return 0;
	if (st != HAL_OK)
		return -1;
	memset(r, 0, sizeof *r);
	r->queue = ts.ts_queue_id;
	r->id = ts.ts_desc_id;
	r->seq = ts.ts_seqnum;
	r->tid = ts.ts_tid;
	r->series = ts.ts_finaltsi;
	r->tries = ts.ts_longretry;
	r->rts_tries = ts.ts_shortretry;
	r->rssi = ts.ts_rssi;
	r->ok = !ts.ts_status;
	r->expired = (ts.ts_status & (HAL_TXERR_TIMER_EXPIRED | HAL_TXERR_XTXOP)) != 0;
	r->underrun = (ts.ts_status & HAL_TXERR_FIFO) || (ts.ts_flags & (HAL_TX_DATA_UNDERRUN | HAL_TX_DELIM_UNDERRUN));
	r->ba = (ts.ts_flags & HAL_TX_BA) != 0;
	if (r->ba)
		r->bitmap = ts.ts_ba_low | (uint64_t)ts.ts_ba_high << 32;
	return 1;
}
unsigned a9k_hal_tx_pending(struct a9k_hal *h, int q) { return h->ah->ah_numTxPending(h->ah, (u_int)q); }
bool a9k_hal_tx_stop(struct a9k_hal *h, uint32_t queues)
{
	bool ok = true;
	for (int i = 0; i < A9K_QUEUES; i++)
		if (h->queue_of[i] >= 0 && (queues & 1u << h->queue_of[i]))
			ok &= h->ah->ah_stopTxDma(h->ah, (u_int)h->queue_of[i]) != AH_FALSE;
	return ok;
}

void a9k_hal_rx_size(struct a9k_hal *h, uint16_t bytes) { ath_hal_setcapability(h->ah, HAL_CAP_RXBUFSIZE, 0, bytes, NULL); }
void a9k_hal_rx_put(struct a9k_hal *h, int low, uint32_t buf) { h->ah->ah_setRxDP(h->ah, buf, low ? HAL_RX_QUEUE_LP : HAL_RX_QUEUE_HP); }
void a9k_hal_rx_enable(struct a9k_hal *h) { h->ah->ah_enableReceive(h->ah); }
void a9k_hal_rx_run(struct a9k_hal *h, bool scan) { h->ah->ah_startPcuReceive(h->ah, scan); }
void a9k_hal_rx_filter(struct a9k_hal *h, bool all_beacons)
{
	h->ah->ah_setRxFilter(h->ah, HAL_RX_FILTER_UCAST | HAL_RX_FILTER_BCAST | HAL_RX_FILTER_MCAST | HAL_RX_FILTER_COMPBAR |
			      (all_beacons ? HAL_RX_FILTER_BEACON : HAL_RX_FILTER_MYBEACON));
	h->ah->ah_setMulticastFilter(h->ah, 0xffffffff, 0xffffffff);
}
bool a9k_hal_rx_stop(struct a9k_hal *h)
{
	h->ah->ah_stopPcuReceive(h->ah);
	h->ah->ah_setRxFilter(h->ah, 0);
	return h->ah->ah_stopDmaReceive(h->ah) != AH_FALSE;
}
int a9k_hal_rx_report(struct a9k_hal *h, void *buf, uint32_t bus, struct a9k_rx_report *r)
{
	struct ath_rx_status rs;
	HAL_STATUS st;
	memset(&rs, 0, sizeof rs);
	st = h->ah->ah_procRxDesc(h->ah, buf, bus, NULL, 0, &rs);
	if (st == HAL_EINPROGRESS)
		return 0;
	memset(r, 0, sizeof *r);
	r->len = rs.rs_datalen;
	r->code = rs.rs_rate;
	r->key = rs.rs_keyix;
	r->rssi = rs.rs_rssi;
	for (int i = 0; i < 3; i++)
		r->rssi_chain[i] = rs.rs_rssi_ctl[i];
	r->bad_crc = (rs.rs_status & HAL_RXERR_CRC) != 0;
	r->bad_mic = (rs.rs_status & (HAL_RXERR_DECRYPT | HAL_RXERR_MIC)) != 0 || (rs.rs_flags & HAL_RX_DECRYPT_BUSY);
	r->key_miss = (rs.rs_status & HAL_RXERR_KEYMISS) != 0;
	r->bad_other = st != HAL_OK || (rs.rs_status & (HAL_RXERR_PHY | HAL_RXERR_FIFO | HAL_RXERR_INCOMP)) || (rs.rs_flags & HAL_RX_HW_UPLOAD_DATA);
	r->more = rs.rs_more != 0;
	r->aggr = rs.rs_isaggr != 0;
	r->last_of_aggr = rs.rs_isaggr && !rs.rs_moreaggr;
	r->sgi = !(rs.rs_flags & HAL_RX_GI);
	r->ht40 = (rs.rs_flags & HAL_RX_2040) != 0;
	r->stbc = (rs.rs_flags & HAL_RX_STBC) != 0;
	r->tsf = rs.rs_tstamp;
	return 1;
}

bool a9k_hal_key_set(struct a9k_hal *h, unsigned slot, const uint8_t *key16, const uint8_t *mac)
{
	HAL_KEYVAL k;
	bool ok;
	memset(&k, 0, sizeof k);
	k.kv_type = HAL_CIPHER_AES_CCM;
	k.kv_len = 16;
	memcpy(k.kv_val, key16, 16);
	ok = h->ah->ah_setKeyCacheEntry(h->ah, (uint16_t)slot, &k, mac, AH_FALSE) != AH_FALSE;
	__builtin_memset(&k, 0, sizeof k);
	__asm__ volatile("" : : "r"(&k) : "memory");
	return ok;
}
void a9k_hal_key_clear(struct a9k_hal *h, unsigned slot) { h->ah->ah_resetKeyCacheEntry(h->ah, (uint16_t)slot); }
void a9k_hal_bss(struct a9k_hal *h, const uint8_t *bssid, uint16_t aid) { h->ah->ah_writeAssocid(h->ah, bssid, aid); }
void a9k_hal_slot(struct a9k_hal *h, bool short_slot) { h->ah->ah_setSlotTime(h->ah, short_slot ? HAL_SLOT_TIME_9 : HAL_SLOT_TIME_20); }

#define INTS (HAL_INT_RXHP | HAL_INT_RXLP | HAL_INT_RXEOL | HAL_INT_RXORN | HAL_INT_TX | HAL_INT_FATAL | HAL_INT_BBPANIC | HAL_INT_GLOBAL)
void a9k_hal_int_on(struct a9k_hal *h) { h->ah->ah_setInterrupts(h->ah, INTS); }
void a9k_hal_int_off(struct a9k_hal *h) { h->ah->ah_setInterrupts(h->ah, 0); }
uint32_t a9k_hal_int_take(struct a9k_hal *h)
{
	HAL_INT s = 0;
	uint32_t r = 0;
	/* (FreeBSD's entry for this knows line interrupts only) */
	bool any = ar9300_get_pending_interrupts(h->ah, &s, HAL_INT_MSI, HAL_MSIVEC_MISC, 0) != AH_FALSE;
	if ((!s || s == (HAL_INT)0xffffffff) && !a9k_hal_there(h))
		return A9K_INT_GONE;
	if (s & (HAL_INT_RXHP | HAL_INT_RXLP | HAL_INT_RXEOL | HAL_INT_RXORN))
		r |= A9K_INT_RX;
	if (s & (HAL_INT_RXEOL | HAL_INT_RXORN))
		r |= A9K_INT_RX_EMPTY;
	if (s & HAL_INT_TX)
		r |= A9K_INT_TX;
	if (s & (HAL_INT_FATAL | HAL_INT_BBPANIC))
		r |= A9K_INT_FATAL;
	return r ? r : any ? A9K_INT_OTHER : 0;
}
bool a9k_hal_calibrate(struct a9k_hal *h, bool lengthy, bool *done)
{
	HAL_BOOL ready = AH_TRUE;
	bool ok = true;
	if (h->cur)
		ok = h->ah->ah_perCalibrationN(h->ah, h->cur, AH_PRIVATE(h->ah)->ah_caps.halRxChainMask, lengthy, &ready) != AH_FALSE;
	*done = ready;
	return ok;
}
void a9k_hal_ani(struct a9k_hal *h)
{
	if (!h->cur)
		return;
	h->ah->ah_rxMonitor(h->ah, &h->stats, h->cur);
	h->ah->ah_aniPoll(h->ah, h->cur);
}
int a9k_hal_noise(struct a9k_hal *h) { return h->cur ? h->ah->ah_getChanNoise(h->ah, h->cur) : -95; }
bool a9k_hal_there(struct a9k_hal *h) { return h->ah->ah_detectCardPresent(h->ah) != AH_FALSE; }
