/*
 * ath9k_hal.h: the seam between the driver (ath9k_drv.c, which knows only the shared station's structures) and Atheros's hardware layer
 * (hal/, which has its own idea of a channel and of the C types). Nothing but plain C types here, so both sides can include it.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef ATH9K_HAL_H
#define ATH9K_HAL_H
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

struct a9k_hal;

enum { A9K_INT_RX = 1, A9K_INT_TX = 2, A9K_INT_FATAL = 4, A9K_INT_RX_EMPTY = 8, A9K_INT_GONE = 16, A9K_INT_OTHER = 32 };
enum { A9K_AC_BE, A9K_AC_BK, A9K_AC_VI, A9K_AC_VO, A9K_QUEUES };	/* our own order, like the hardware layer's: more is more urgent */
enum { A9K_FRAME_NORMAL, A9K_FRAME_PSPOLL, A9K_FRAME_PROBE_RESP };
enum { A9K_AGGR_NONE, A9K_AGGR_FIRST, A9K_AGGR_MIDDLE, A9K_AGGR_LAST };
#define A9K_NO_KEY (-1)
#define A9K_DESC_STRIDE 128		/* a transmit descriptor is 24 words; the rest is room */
#define A9K_TS_ENTRY 36			/* one transmit report */
#define A9K_FIFO 8			/* chains the card takes per transmit queue */
#define A9K_RX_HEAD 48			/* the card writes its report in front of the frame */
#define A9K_KEYS_MIN 8

struct a9k_info {
	uint8_t mac[6], tx_chains, rx_chains;	/* chains: masks */
	bool ht, ht20_sgi, rx_stbc, tx_stbc, rts_delims;
	uint16_t rx_depth[2], keys;		/* rx_depth: high priority, low priority */
	uint32_t mac_version, mac_revision;
};
struct a9k_channel { uint16_t freq; int8_t max_dbm; bool passive, radar, ht20, ht40_up, ht40_down; };
struct a9k_series { uint8_t tries, code; bool ht40, sgi, rts, stbc; uint16_t us; };	/* us: this frame or aggregate at this rate */
struct a9k_frame {
	uint32_t buf; uint16_t buf_len;		/* what the card reads, with the filler behind the header */
	uint16_t air_len;			/* what goes out: without the filler, with MIC and checksum */
	uint16_t id; uint8_t queue, type; int16_t key; bool noack;
	uint8_t place, delims; uint32_t aggr_len;	/* A9K_AGGR_*, delimiters behind this one, length of the whole aggregate (first one only) */
	uint8_t rts_code;
};
struct a9k_tx_report {
	uint8_t queue, tid, series, tries, rts_tries; uint16_t id, seq; int8_t rssi;
	bool ok, ba, expired, underrun; uint64_t bitmap;	/* bitmap: from seq on, only with ba */
};
struct a9k_rx_report {
	uint16_t len; uint8_t code, key; int8_t rssi, rssi_chain[3];
	bool bad_crc, bad_mic, bad_other, more, aggr, last_of_aggr, sgi, ht40, stbc, key_miss;
	uint32_t tsf;
};

int a9k_hal_attach(struct a9k_hal **h, void *os, uint16_t device, struct a9k_info *info);
void a9k_hal_detach(struct a9k_hal *h);
int a9k_hal_channels(struct a9k_hal *h, struct a9k_channel *c, int max);
int a9k_hal_reset(struct a9k_hal *h, uint16_t freq, bool ht, int ht40, bool only_channel);	/* ht40: 0, +1, -1 */
void a9k_hal_mac(struct a9k_hal *h, const uint8_t *mac);	/* from the next reset on */
void a9k_hal_off(struct a9k_hal *h);
void a9k_hal_power_limit(struct a9k_hal *h, int half_dbm);	/* after a reset: it is for that channel */

void a9k_hal_status_ring(struct a9k_hal *h, void *p, uint32_t bus, uint16_t entries);
int a9k_hal_queue(struct a9k_hal *h, int ac);			/* the number of the card's queue */
bool a9k_hal_queue_set(struct a9k_hal *h, int q, int aifs, int cw_min, int cw_max, int txop_us);
void a9k_hal_tx_desc(struct a9k_hal *h, void *d, void *first, const struct a9k_frame *f, const struct a9k_series *s);
void a9k_hal_tx_link(struct a9k_hal *h, void *d, uint32_t next);
void a9k_hal_tx_put(struct a9k_hal *h, int q, uint32_t desc);
int a9k_hal_tx_report(struct a9k_hal *h, struct a9k_tx_report *r);	/* 1: one, 0: none yet, -1: rubbish in the ring */
bool a9k_hal_tx_stop(struct a9k_hal *h, uint32_t queues);	/* a mask; true when all of them stand */
unsigned a9k_hal_tx_pending(struct a9k_hal *h, int q);

void a9k_hal_rx_size(struct a9k_hal *h, uint16_t bytes);	/* room for a frame behind the report */
void a9k_hal_rx_put(struct a9k_hal *h, int low, uint32_t buf);
int a9k_hal_rx_report(struct a9k_hal *h, void *buf, uint32_t bus, struct a9k_rx_report *r);	/* 1: a frame, 0: not yet */
void a9k_hal_rx_enable(struct a9k_hal *h);
void a9k_hal_rx_run(struct a9k_hal *h, bool scan);
void a9k_hal_rx_filter(struct a9k_hal *h, bool all_beacons);
bool a9k_hal_rx_stop(struct a9k_hal *h);

bool a9k_hal_key_set(struct a9k_hal *h, unsigned slot, const uint8_t *key16, const uint8_t *mac);
void a9k_hal_key_clear(struct a9k_hal *h, unsigned slot);
void a9k_hal_bss(struct a9k_hal *h, const uint8_t *bssid, uint16_t aid);
void a9k_hal_slot(struct a9k_hal *h, bool short_slot);

void a9k_hal_int_on(struct a9k_hal *h);
void a9k_hal_int_off(struct a9k_hal *h);
uint32_t a9k_hal_int_take(struct a9k_hal *h);			/* A9K_INT_*, acknowledged; 0: not ours */
bool a9k_hal_calibrate(struct a9k_hal *h, bool lengthy, bool *done);	/* false: the chip needs a reset */
void a9k_hal_ani(struct a9k_hal *h);
int a9k_hal_noise(struct a9k_hal *h);				/* dBm */
bool a9k_hal_there(struct a9k_hal *h);

/* what the hardware layer needs of the system; ath9k_drv.c has them */
uint32_t a9k_os_read32(void *os, unsigned off);
void a9k_os_write32(void *os, unsigned off, uint32_t v);
void *a9k_os_zalloc(size_t n);
void a9k_os_free(void *p);
void a9k_os_vlog(const char *what, const char *f, __builtin_va_list ap);
void ath9k_os_broken(const char *what);
void ath9k_os_delay_us(unsigned us);
#endif
