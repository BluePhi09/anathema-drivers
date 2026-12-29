/* card.h: what the tests (test_card.c) see of the made-up card (card.c). SPDX-License-Identifier: BSD-3-Clause */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
struct card_type { const char *name; uint16_t id; uint32_t chip_id, version; uint16_t subvendor, subdevice; };
extern const struct card_type *card_type;
struct card_sent { bool mgmt; uint32_t len; uint8_t mode, tid, flags0, d[2000]; };
#define SENT 2048
extern struct card_sent card_sent[SENT]; extern uint32_t card_nsent;	/* frames on the air */
struct card_rx {					/* one part (MSDU) of a received frame */
	const uint8_t *hdr; uint32_t hlen;		/* its header as on the air, with the packet number behind it if protected */
	const uint8_t *body; uint32_t len;		/* from LLC on */
	uint8_t da[6], sa[6];
	bool first, last, decrypt_err, fcs_err, no_peer, raw, clear, no_pn, pad;	/* CLEAR: the card says it was not encrypted */
	/* a card that is wrong: SAYS: the length it names, plus one; STRAY: an address of nobody; UNDONE: not filled yet; LLC: that in the packet
	 * number's place; OFFLOAD: with the short header of frames the firmware answers itself */
	uint32_t says; bool stray, undone, llc, offload;
};
void card_htt(const void *p, uint32_t len);			/* any message of the data path */
extern const struct card_msg { uint8_t rx_ind, frag_ind, tx_done, log; } card_msg;
void card_counts_sendings(void *ar);				/* the firmware says it can report statistics of each peer */
uint32_t card_odd(const void *ar), card_waiting(const void *ar);	/* what the driver AR has counted, and frames it believes to be there */
int card_unset(void);
int card_receive(const struct card_rx *r, int parts);	/* 0: gone in; -1: no room */
struct card_switches {
	bool hung, stuck, lose_reports, crash_loop, no_ready, slow, no_scan_end, mute, no_key_word, no_bmi, long_reset, lag;
	struct { u32 says, units, size; } wants;	/* the firmware wants memory: how many requests it says there are, and the one it names */
	uint32_t dies_at, nread;		/* DIES_AT: from this read on it answers nothing but ones, and does nothing any more */
	uint32_t ahead;				/* AHEAD: the engines say they have sent that many more than they were given */
	uint32_t odd;				/* ODD: one of so many messages (and half as many lengths) is damaged on its way up */
	bool gone;
	uint32_t report;			/* REPORT: status of the next send reports */
};
extern struct card_switches card_sw;
extern struct card_count { uint32_t boots, fw_bytes, board_bytes, wmi, htt, keys, scans, irqs, reports, lost, resets, crashes, peers, credits_max, rx_buffers, echo; } card_n;
extern uint8_t card_key[4][16]; extern uint32_t card_key_len[4]; extern uint8_t card_key_peer[4][6];
extern unsigned card_faults;
extern uint8_t card_mac[6]; extern const uint8_t *card_beacon; extern uint32_t card_beacon_len; extern uint32_t card_beacon_freq;
void card_power_on(void); void card_crash(void); void card_ap_gone(void); bool card_irq(void); void card_step(void); void card_rings(const char *when); int card_left(void);
void card_beacon_now(uint32_t freq);
void card_hears_mgmt(uint32_t freq, const uint8_t *f, uint32_t len, bool failed);
void card_seed(uint32_t s);
uint32_t card_running(void);
