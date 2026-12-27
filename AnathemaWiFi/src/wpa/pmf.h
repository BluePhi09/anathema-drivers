/*
 * Protected management frames (IEEE 802.11w; 802.11-2020 11.13 SA Query, 12.5.4 BIP, 12.6.19 receiving robust
 * management frames), the station's side: which management frames from the access point are believed once the keys are
 * set, the integrity check of the group addressed ones, and the question to the access point whether it still knows us.
 * Plain C with no allocation, so the kext and the host test build the same file. The caller serialises the calls.
 *
 * SPDX-License-Identifier: ISC (pmf.c ports functions from OpenBSD's net80211; see its header)
 */
#ifndef ANX_PMF_H
#define ANX_PMF_H
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { ANX_MMIE_LEN = 18, ANX_IGTK_LEN = 16 };
enum { ANX_PMF_QUERY_RETRY_MS = 206, ANX_PMF_QUERY_PAUSE_MS = 10000,
	ANX_PMF_QUERY_TRIES = 5 };   /* 201 and 1000 TU; our own pause; how often it must have been asked before it is over */

struct anx_pmf {
	uint8_t own[6], bssid[6];
	int on;                     /* negotiated with this access point */
	int keyed;                  /* the pairwise key is installed: from here on robust frames must be protected */
	struct { uint8_t key[ANX_IGTK_LEN]; uint64_t ipn; int set; } igtk[2]; /* key ids 4 and 5; ipn: the last one taken */
	int query;                  /* an SA Query is running */
	uint16_t trid;              /* ... and its transaction identifier */
	uint64_t query_start, query_sent;
	int queried;                /* query_start is valid */
	int asked;                  /* questions sent in this query */
	uint32_t forged, replayed, clear; /* dropped: bad MIC or no key; old packet number; not protected */
};

/* 1 if both ends will protect, 0 if not, -1 if this network must not be joined. AP_RSN: its RSN element (48, length,
 * ...) or NULL. CAN: this card and driver do it. MUST: we insist (WPA3) */
int anx_pmf_negotiate(const uint8_t *ap_rsn, size_t len, int can, int must);
int anx_pmf_required(const uint8_t *ap_rsn, size_t len);            /* does the network take nobody without? */

void anx_pmf_start(struct anx_pmf *p, const uint8_t own[6], const uint8_t bssid[6], int on); /* a new association */
void anx_pmf_keyed(struct anx_pmf *p);                              /* the pairwise key went in */
/* an IGTK from the 4-way or group key handshake. 1: new, 0: in use already (its counter stays), -1: not a valid key */
int anx_pmf_set_igtk(struct anx_pmf *p, unsigned kid, const uint8_t ipn[6], const uint8_t *key, size_t len);

enum anx_pmf_verdict {
	ANX_PMF_DROP = 0,           /* pretend it never came */
	ANX_PMF_PASS,               /* act on it as without protection; the length may be shorter: the MIC is taken off */
	ANX_PMF_REPLY,              /* an SA Query from the access point: send OUT as the body of a protected action frame */
	ANX_PMF_ASK,                /* maybe forged, maybe it forgot us: an SA Query began, send OUT (protected) and call tick */
};
/* a management frame (header, no FCS) from the air, before anybody acts on it. DECRYPTED: it came encrypted with the
 * pairwise key, and the card or the driver has checked its MIC and packet number */
enum anx_pmf_verdict anx_pmf_rx(struct anx_pmf *p, const uint8_t *f, size_t *len, int decrypted, uint64_t now_ms,
    uint16_t trid, uint8_t out[4]);

enum anx_pmf_tick { ANX_PMF_IDLE = 0, ANX_PMF_WAIT, ANX_PMF_SEND, ANX_PMF_LOST };
/* while a query runs, every 50 ms or so: SEND = send OUT again, LOST = no answer in time, the association is over */
enum anx_pmf_tick anx_pmf_poll(struct anx_pmf *p, uint64_t now_ms, uint8_t out[4]);

/* an association answered with status 30, "refused temporarily; try again later": the access point still holds our old,
 * protected association and is asking that one whether it lives. The milliseconds it wants us to wait, from the Timeout
 * Interval element among IES, or 0 if it names none */
uint32_t anx_pmf_comeback_ms(const uint8_t *ies, size_t len);

/* 1 for a management frame that 802.11w protects (deauthentication, disassociation, robust action frames) */
int anx_pmf_is_robust(const uint8_t *f, size_t len);
/* the BIP MIC (AES-128-CMAC, 64 bit) of a group addressed management frame that ends with an MMIE; F is not changed */
void anx_bip_mic(const uint8_t key[ANX_IGTK_LEN], const uint8_t *f, size_t len, uint8_t mic[8]);

#ifdef __cplusplus
}
#endif
#endif
