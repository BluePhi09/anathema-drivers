/*
 * WPA3-Personal's authentication (SAE, IEEE 802.11-2020 12.4), the station side, group 19 (P-256) only: the password
 * element in both forms (hunting and pecking, hash-to-element), commit, confirm, and the PMK for the 4-way handshake.
 * Plain C with no allocation and no clock, so the kext and the host test build the same file. The caller sends the
 * frames, repeats them, and gives up in time.
 *
 * SPDX-License-Identifier: ISC (see sae.c)
 */
#ifndef ANX_SAE_H
#define ANX_SAE_H
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { ANX_SAE_FRAME_MAX = 6 + 2 + 32 + 64 + 3 + 255 };   /* an authentication frame's body */
enum { ANX_SAE_TOKENS = 2 };                              /* this often we begin again with an access point's token */

enum anx_sae_result {
	ANX_SAE_IGNORED,        /* not for this moment, or not to be believed: go on waiting */
	ANX_SAE_SEND_COMMIT,    /* the access point wants its token back: send the commit again */
	ANX_SAE_SEND_CONFIRM,   /* its commit is good: send the confirm */
	ANX_SAE_DONE,           /* it knows the password too: pmk is there */
	ANX_SAE_REFUSED,        /* it said no; status has its number */
};
enum anx_sae_state { ANX_SAE_IDLE, ANX_SAE_COMMITTED, ANX_SAE_CONFIRMED, ANX_SAE_ACCEPTED };

struct anx_sae {
	int state, h2e;
	uint8_t pwe[65];                /* the password as a point */
	uint8_t rand[32];
	uint8_t scalar[32], element[64];
	uint8_t peer_scalar[32], peer_element[64];
	uint8_t kck[32], pmk[32], pmkid[16];
	uint8_t token[255];
	unsigned token_len, tokens;
	uint16_t confirms;              /* confirms sent, each has its own number */
	uint16_t status;                /* with ANX_SAE_REFUSED */
};

/* a new exchange: the password element. H2E: 1 when the network can do it. 0 when good, -1: no such password or name */
int anx_sae_start(struct anx_sae *s, int h2e, const uint8_t own[6], const uint8_t bssid[6], const uint8_t *ssid,
    size_t ssid_len, const char *pass, size_t pass_len);
/* our commit, from 64 random bytes. 0 when good, -1: draw others (one time in four thousand million) */
int anx_sae_commit(struct anx_sae *s, const uint8_t random[64]);
/* the frames' bodies, from the algorithm number on; the length, 0 when it is not their time */
size_t anx_sae_commit_body(const struct anx_sae *s, uint8_t out[ANX_SAE_FRAME_MAX]);
size_t anx_sae_confirm_body(struct anx_sae *s, uint8_t out[ANX_SAE_FRAME_MAX]);
/* an authentication frame's body from the access point */
enum anx_sae_result anx_sae_input(struct anx_sae *s, const uint8_t *body, size_t len);
/* everything secret away. Always at the end, whatever it was */
void anx_sae_wipe(struct anx_sae *s);

/* does a beacon's element list offer hash-to-element (RSNX element, bit 5)? *ONLY: it takes nothing else */
int anx_sae_offers_h2e(const uint8_t *ies, size_t len, int *only);
/* does this RSN element (48) offer SAE with CCMP for pairs and groups? *MUST: it takes only clients that insist on protected
 * management frames */
int anx_sae_offered(const uint8_t *rsn, size_t len, int *must);
/* does it offer WPA2-Personal with CCMP too? */
int anx_rsn_offers_psk(const uint8_t *rsn, size_t len);

/* exposed for the tests */
int anx_sae_pt(uint8_t pt[65], const uint8_t *ssid, size_t ssid_len, const char *pass, size_t pass_len, const char *id,
    size_t id_len);
int anx_sae_pwe_from_pt(uint8_t pwe[65], const uint8_t pt[65], const uint8_t a[6], const uint8_t b[6]);
int anx_sae_commit_values(struct anx_sae *s, const uint8_t rand[32], const uint8_t mask[32]);
/* the KDF of 802.11 12.7.1.7.2 with SHA-256; also the pairwise keys of AKM 8 come from it */
void anx_kdf_sha256(const uint8_t *key, size_t key_len, const char *label, const uint8_t *context, size_t context_len,
    uint8_t *out, size_t len);

#ifdef __cplusplus
}
#endif
#endif
