/*
 * qwx_glue.h: what the chip code (qwx.c, if_qwx_pci.c, C) and the station code (QwxBackend.cpp) call of each other.
 * The card's lock is held in every call, both ways (see qwx_compat.h).
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef QWX_GLUE_H
#define QWX_GLUE_H

#include <stdint.h>
#include <stddef.h>

struct qwx_softc;
struct mbuf;

#ifdef __cplusplus
extern "C" {
#endif

/* ---- station code -> chip code ---- */
/* map of BAR0, the PCI ids; allocates the softc, the MHI rings and the copy engine pipes. NULL on failure. The
 * interrupt must be enabled before: the MSI address and data the rings get are read from the PCI capability. */
struct qwx_softc *qwx_card_attach(void *os, volatile void *bar0, size_t bar0_len, uint64_t bar0_phys);
void	qwx_card_detach(struct qwx_softc *);
int	qwx_card_up(struct qwx_softc *, const uint8_t *mac);	/* firmware boot up to a virtual interface; sleeps */
void	qwx_card_down(struct qwx_softc *);
int	qwx_card_is_dead(struct qwx_softc *);			/* it said so itself, or qwx_card_dead() did */
void	qwx_card_dead(struct qwx_softc *);			/* the firmware no longer answers; qwx_card_down() is next */
uint64_t qwx_card_tx_errors(struct qwx_softc *);		/* frames nobody acknowledged */
int	qwx_card_intr(struct qwx_softc *);			/* non-zero: there was something */
void	qwx_card_timeouts(struct qwx_softc *, uint64_t now_ms);
int	qwx_card_scan(struct qwx_softc *, const uint8_t *ssid, uint8_t ssid_len, const uint8_t *chans, int nchans,
	    int passive);
void	qwx_card_scan_abort(struct qwx_softc *);
/* the country: two letters, or "00" for what the access points around and the firmware say. Kept over a restart.
 * Sent by the next qwx_card_reg_update() */
void	qwx_card_set_country(struct qwx_softc *, const char cc[2]);
/* give the firmware a country and a list of channels that are waiting; sleeps. After qwx_glue_reg_changed(), and
 * before a scan or a join */
void	qwx_card_reg_update(struct qwx_softc *);
/* what an AP's beacon asks of its stations */
struct qwx_bss_params {
	uint8_t short_slot, short_preamble, protection;	/* 2.4 GHz with 802.11b stations: long, long, yes */
	uint8_t dtim_period;				/* 0: not known */
};
int	qwx_card_switch(struct qwx_softc *, uint8_t channel);	/* while associated: the AP is on another channel now */
int	qwx_card_bss(struct qwx_softc *, const struct qwx_bss_params *);	/* while associated; nothing new: no-op */
struct qwx_join {
	uint8_t bssid[6];
	uint8_t channel;		/* IEEE number */
	uint16_t beacon_interval, capinfo;
	uint8_t nrates, rates[16];
	int rsn;			/* keys will follow */
	int pmf;			/* protected management frames agreed on */
	struct qwx_bss_params bss;
};
int	qwx_card_auth(struct qwx_softc *, const struct qwx_join *);	/* vdev on the channel, the AP as a peer */
int	qwx_card_assoc(struct qwx_softc *);			/* before the association request */
int	qwx_card_run(struct qwx_softc *, uint16_t aid);	/* after the association response */
void	qwx_card_leave(struct qwx_softc *);			/* from whatever state auth/assoc/run reached */
int	qwx_card_key(struct qwx_softc *, int pairwise, uint8_t index, const uint8_t *key, uint8_t len);
/* FRAME is a whole 802.11 frame without FCS, copied. 0 or an errno (ENOSPC: full) */
int	qwx_card_tx_mgmt(struct qwx_softc *, const uint8_t *frame, size_t len);
int	qwx_card_tx_waiting(struct qwx_softc *);
int	qwx_card_mgmt_waiting(struct qwx_softc *);		/* management frames not reported yet */
uint32_t qwx_card_tx_mark(struct qwx_softc *);
int	qwx_card_tx_before(struct qwx_softc *, uint32_t mark);
int	qwx_card_tx_take_back(struct qwx_softc *, uint32_t mark, uint64_t at);
int	qwx_card_tx_doubt(struct qwx_softc *, int keep);
int	qwx_card_tx_flush(struct qwx_softc *);
int	qwx_card_tx_null(struct qwx_softc *);
int	qwx_card_tx_data(struct qwx_softc *, const uint8_t *hdr, size_t hdrlen, const uint8_t *body, size_t bodylen);
const uint8_t *qwx_card_mac(struct qwx_softc *);
const char *qwx_card_name(struct qwx_softc *);
uint32_t qwx_card_fwver(struct qwx_softc *);

/* What became of the frames, numbers only: a card that joins and then carries nothing looks the same from outside
 * whatever the reason is. TX by the chip's release reason (0: acknowledged), the refused ones by its error code */
struct qwx_counts {
	uint32_t given, tx[8], fw_ok, fw_bad;		/* data frames; the last two: reported by the firmware instead */
	uint32_t reo_err[16];				/* came by the error ring, refused by the reorder unit */
	uint32_t dma_err[16];				/* refused by the receive DMA: 3 not decrypted, 5 in clear */
	uint32_t reo_bad;				/* on the usual ring, marked as an error */
};
void	qwx_card_counts(struct qwx_softc *, struct qwx_counts *, int anew);
int	qwx_card_has_5ghz(struct qwx_softc *);
int	qwx_card_channel_ok(struct qwx_softc *, uint8_t ieee);
int	qwx_card_tx_rate(struct qwx_softc *);			/* kbit/s of the last frame sent */

int	qwx_card_rssi(struct qwx_softc *);			/* dBm, 0: not known */

/* what the chip code needs from below: declared in qwx_compat.h for C */
void	qwx_os_dma_free(void *handle);

/* mbufs, for the station code (no lock needed) */
uint8_t	*qwx_frame_data(struct mbuf *, int *len);
const uint8_t *qwx_frame_iv(struct mbuf *);	/* a group frame's CCMP header as it came over the air, or NULL */
void	qwx_frame_set_next(struct mbuf *, struct mbuf *);
struct mbuf *qwx_frame_next(struct mbuf *);
void	qwx_frame_note(struct mbuf *, uint64_t);
uint64_t qwx_frame_noted(struct mbuf *);
void	qwx_frame_free(struct mbuf *);

/* ---- chip code -> station code ---- */
/* a management frame, without FCS, and the IEEE channel it was received on (0: a 6 GHz one); the station code takes the mbuf */
void	qwx_glue_mgmt_rx(void *os, struct mbuf *m, int rssi, uint32_t channel);
/* a decrypted 802.11 data frame, header first; the station code takes the mbuf */
void	qwx_glue_data_rx(void *os, struct mbuf *m, int rssi, uint32_t rxi_flags);
void	qwx_glue_scan_done(void *os, int failed);
void	qwx_glue_tx_done(void *os);				/* the TX ring has room */
void	qwx_glue_beacon_miss(void *os);
void	qwx_glue_reg_changed(void *os);				/* qwx_card_reg_update() has something to do */
void	qwx_glue_fw_crash(void *os);
void	qwx_glue_bus_master(void *os);				/* the card is reset: it may use the bus from here on */

#ifdef __cplusplus
}
#endif
#endif
