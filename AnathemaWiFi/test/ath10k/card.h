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
};
int card_receive(const struct card_rx *r, int parts);	/* 0: gone in; -1: no room */
struct card_switches {
	bool hung, stuck, lose_reports, crash_loop, no_ready, slow, no_scan_end, bad_status, mute, no_key_word;
	int no_board; uint32_t report;			/* REPORT: status of the next send reports */
};
extern struct card_switches card_sw;
extern struct card_count { uint32_t boots, fw_bytes, board_bytes, wmi, htt, keys, scans, irqs, reports, lost, resets, crashes, peers, credits_max, rx_buffers, echo; } card_n;
extern uint8_t card_key[4][16]; extern uint32_t card_key_len[4]; extern uint8_t card_key_peer[4][6];
extern unsigned card_faults;
extern uint8_t card_mac[6]; extern const uint8_t *card_beacon; extern uint32_t card_beacon_len; extern uint32_t card_beacon_freq;
void card_power_on(void); void card_crash(void); void card_ap_gone(void); bool card_irq(void); void card_step(void); void card_rings(const char *when); int card_left(void);
void card_beacon_now(uint32_t freq);
uint32_t card_running(void);
