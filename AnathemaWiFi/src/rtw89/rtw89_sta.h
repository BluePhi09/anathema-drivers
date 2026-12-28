/*
 * rtw89_sta.h: one station interface on Realtek's rtw89, as Rtw89Backend.cpp and the host tests see it. No type of
 * linux/ or of the operating system in here.
 *
 * Every function takes the card lock itself and may sleep, except where it says otherwise. Events come with the card lock
 * held, from the interrupt thread or a worker: they may only note things down and must not call back.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef RTW89_STA_H
#define RTW89_STA_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

struct rtw_sta_events {
	void (*scan_done)(void *ctx, int error);	/* 0, or a negative errno; -125 (cancelled) after an abort */
	/* any management frame, without its checksum; SIGNAL in dBm */
	void (*mgmt)(void *ctx, const uint8_t *frame, size_t len, int signal, int channel);
	/* a data frame from the network that passed the replay check, as Ethernet header and payload */
	void (*data)(void *ctx, const uint8_t eth[14], const uint8_t *payload, size_t len);
	void (*beacon_loss)(void *ctx);
	void (*fatal)(void *ctx);			/* the firmware died: stop and start again */
	void (*tx_space)(void *ctx);			/* rtw_sta_tx() said -EBUSY and may be tried again */
	void (*radio_switch)(void *ctx, int off);
	void (*forgotten)(void *ctx);			/* protected management frames: the access point does not know us any more */
};

/* finds the driver for the card and lets it read the efuse. OS: what the rtw_os_* PCI functions get. The two worker threads
 * have to run (rtw_lnx_worker) */
int rtw_sta_probe(void *os, uint16_t vendor, uint16_t device, uint16_t subvendor, uint16_t subdevice,
    const struct rtw_sta_events *ev, void *ctx);
void rtw_sta_remove(void);
void rtw_sta_info(uint8_t mac[6], char fw[32], unsigned *bands);

int rtw_sta_start(const uint8_t mac[6]);		/* MAC: NULL for the card's own */
void rtw_sta_stop(void);
int rtw_sta_numbers_lost(void);			/* after rtw_sta_poll(): true once if the link has to be made anew (../wpa/replay_row.h) */
int rtw_sta_start_anew(void);			/* true if the driver wants the card started anew, until it is */
void rtw_sta_poll(void);				/* every second: the radio switch, and whether the firmware lives */

struct rtw_sta_scan {
	const uint8_t *channels;			/* IEEE numbers, 2.4 and 5 GHz; NCHANNELS 0: all that are allowed */
	unsigned nchannels;
	const uint8_t *ssid;
	unsigned ssid_len;
	int passive;
};
int rtw_sta_scan(const struct rtw_sta_scan *q);		/* scan_done() follows if this returns 0 */
void rtw_sta_scan_abort(void);

/* joining: join (channel, station entry), then authentication and association frames through rtw_sta_tx_mgmt(), authenticated(),
 * associated() with the response's elements, keys, authorize() */
struct rtw_sta_bss {
	uint8_t bssid[6];
	uint8_t channel;
	uint16_t beacon_int, capability;
	const uint8_t *ies;				/* of its beacon or probe response */
	size_t ies_len;
};
int rtw_sta_join(const struct rtw_sta_bss *b);
int rtw_sta_authenticated(void);
/* body of the association request (after the 802.11 header); EXTRA: the RSN element. Its length, or < 0 */
int rtw_sta_assoc_body(uint8_t *out, size_t size, const uint8_t *ssid, size_t ssid_len, const uint8_t *extra, size_t extra_len);
int rtw_sta_associated(uint16_t aid, const uint8_t *ies, size_t ies_len);
int rtw_sta_authorize(void);
/* REASON: said to the access point, 0 to say nothing. What waits is thrown away, what the card has goes out first. 1: the card kept
 * frames for a second and sends nothing any more; stop and start it. Harmless when not joined */
int rtw_sta_leave(int reason);
/* Frames the card has not reported yet; -1 while a scan holds them back. The pairwise key may be changed at 0: from rtw_sta_wait_begin()
 * on the card gets no data until the new key is in, or the link ends */
int rtw_sta_waiting(void);
void rtw_sta_wait_begin(void);
void rtw_sta_drop(void);
/* a CCMP key. RSC: the packet number to start after (group keys), least significant byte first, or NULL */
int rtw_sta_set_key(int pairwise, unsigned idx, const uint8_t key[16], const uint8_t rsc[6]);

/* protected management frames for this link: after rtw_sta_join(), before the pairwise key. From that key on farewells and action frames
 * go out protected and unprotected ones are not believed; ends with rtw_sta_leave() */
int rtw_sta_protect(void);
/* the key (number 4 or 5) under which the access point signs such frames to everybody; IPN: the last packet number. 1: new, 0: in use
 * already, -1: no valid key. The check is ours, the card isn't told */
int rtw_sta_set_mgmt_key(unsigned kid, const uint8_t key[16], const uint8_t ipn[6]);

/* a management frame to the access point; FC: its frame control field */
int rtw_sta_tx_mgmt(uint16_t fc, const uint8_t *body, size_t len);
/* an Ethernet frame. -EBUSY (-16): the queue is full. Data before rtw_sta_authorize() is refused, EAPOL isn't */
int rtw_sta_tx(const uint8_t *eth, size_t len);

struct rtw_sta_state { int8_t signal; uint16_t width_mhz; uint32_t tx_rate_100k, rx_rate_100k;
	uint64_t tx_ok, tx_fail, rx_frames, rx_dropped, rx_replayed, beacons;
	/* what most of rx_dropped is made of: sent again though we had it, in clear text on a network with keys, fragments,
	 * data before the keys were agreed */
	uint32_t rx_twice, rx_clear, rx_pieces, rx_early; };
void rtw_sta_get(struct rtw_sta_state *s);

/* 0: channel CH may not be used, 1: listening only until an access point was heard, 2: free (the project's world table) */
int rtw_sta_channel_rule(int ch);

/* 1 while the machine's switch keeps the radio off, as last seen (radio_switch() reports changes) */
int rtw_sta_radio_off(void);

/* rtw89_lnx.c, for the OS layer; the card lock is held around all of them */
void rtw_lnx_start(void);			/* before the two threads that call rtw_lnx_worker(0) and (1) */
void rtw_lnx_worker(int wiphy);			/* returns after rtw_lnx_stop() */
void rtw_lnx_stop(void);
/* from the interrupt thread, HARD: an interrupt came, or may have. One round of reception and transmission reports */
enum { RTW_LNX_MORE = 1, RTW_LNX_WORK = 2 };	/* call it again (HARD 0); there was something to do: how much, from bit 8 on */
int rtw_lnx_interrupt(int hard);
unsigned rtw_lnx_reserve(void);			/* memory for a card not started yet; how many pieces could not be had */
void rtw_lnx_receive_all(void);			/* returns when all that the card had received by now went through; sleeps */
unsigned rtw_skb_outstanding(void);
void rtw_skb_free_all(void);

#ifdef __cplusplus
}
#endif
#endif
