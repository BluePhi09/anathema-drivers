/*
 * The station side of the WPA2-PSK key agreement (IEEE 802.11-2016 12.7: the 4-way and group key handshakes),
 * for AKM PSK with CCMP, EAPOL-Key descriptor version 2 (HMAC-SHA1 MIC, AES key wrap), and for AKM SAE (version 0:
 * SHA-256 KDF, AES-CMAC MIC, AES key wrap).
 * Plain C with no allocation, so the kext and the host test build the same file.
 *
 * SPDX-License-Identifier: ISC (wpa.c ports functions from OpenBSD's net80211; see its header)
 */
#ifndef ANX_WPA_H
#define ANX_WPA_H
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
	ANX_WPA_EV_SEND = 1 << 0,        /* OUT holds an EAPOL packet to send (unprotected, before the PTK is set) */
	ANX_WPA_EV_INSTALL_PTK = 1 << 1, /* install tk() as the pairwise key, after sending OUT */
	ANX_WPA_EV_INSTALL_GTK = 1 << 2, /* install gtk (gtk_idx, gtk_len, gtk_rsc) as the group key */
	ANX_WPA_EV_DONE = 1 << 3,        /* the 4-way handshake is complete: open the port */
	ANX_WPA_EV_BAD_MIC = 1 << 4,     /* a packet failed its MIC (wrong password, if it is message 3) */
	ANX_WPA_EV_IGNORED = 1 << 5,
	ANX_WPA_EV_INSTALL_IGTK = 1 << 7, /* give igtk (igtk_id, igtk_ipn) to anx_pmf_set_igtk() */
	ANX_WPA_EV_BAD_IE = 1 << 6,      /* message 3's RSN element is not the beacon's: leave (reason 17), install nothing */
};
enum { ANX_WPA_REASON_IE_DIFFERS = 17 }; /* 802.11 reason code for ANX_WPA_EV_BAD_IE */

struct anx_wpa {
	uint8_t pmk[32];
	uint8_t aa[6];              /* the authenticator (the AP) */
	uint8_t spa[6];             /* us */
	uint8_t snonce[32];         /* the caller fills it with random bytes before the handshake */
	uint8_t anonce[32];
	uint8_t ptk[48];            /* KCK 16, KEK 16, TK 16 */
	uint8_t tptk[48];
	int ptk_set, tptk_set;
	uint64_t replay;            /* the last replay counter accepted */
	int replay_set;
	uint8_t gtk[32];
	int gtk_len, gtk_idx;
	uint8_t gtk_rsc[8];
	uint8_t igtk[16];           /* the key that checks group addressed management frames */
	int igtk_id;
	uint8_t igtk_ipn[6];
	uint8_t ie[64];             /* our RSN element, as sent in the association request */
	int ie_len;
	uint8_t ap_ie[2 + 255];     /* the AP's RSN element from its beacon or probe response */
	int ap_ie_len;
	uint8_t ap_xe[2 + 255];     /* its RSN extension element (244), if any */
	int ap_xe_len;
	int sae;                    /* 1: AKM SAE (anx_wpa_sae_ie), pmk comes from anx_sae */
	/* the group keys handed out for installing with this AP, by key id: the same key again is not a new one */
	struct { uint8_t key[32]; int len; } gtk_in[4];
	int done;
};

/* PMK from a passphrase (PBKDF2-SHA1, 4096 rounds, salt = SSID). 0 on success. */
int anx_wpa_pmk_from_passphrase(uint8_t pmk[32], const char *pass, const uint8_t *ssid, size_t ssid_len);
/* start a new handshake with AA (keeps pmk, spa, snonce, ie). AP_IES: the elements of the AP's beacon or probe
 * response (the whole list, or its RSN element alone): message 3 must repeat the RSN element in it, so without one
 * every message 3 is refused */
void anx_wpa_reset(struct anx_wpa *w, const uint8_t aa[6], const uint8_t *ap_ies, size_t ap_ies_len);
/* before anx_wpa_input: 1 when the packet is message 1 with an ANonce not seen before, for which the caller draws a
 * fresh snonce. An AP that repeats message 1 keeps its ANonce, and the SNonce must stay too: its message 3 may
 * answer our first message 2 */
int anx_wpa_wants_snonce(const struct anx_wpa *w, const uint8_t *pkt, size_t len);
/* the RSN element for PSK with CCMP/CCMP, written to w->ie */
void anx_wpa_default_ie(struct anx_wpa *w);
/* the same, but it promises protected management frames (802.11w, BIP-CMAC-128). Only after anx_pmf_negotiate() said 1 */
void anx_wpa_pmf_ie(struct anx_wpa *w);
/* the element for SAE, always with protected management frames (REQUIRED: we won't do without them), and with H2E the RSN
 * extension element behind it. From here on the handshake is SAE's */
void anx_wpa_sae_ie(struct anx_wpa *w, int required, int h2e);
/* an EAPOL packet from the AP (what follows ethertype 0x888e). Returns ANX_WPA_EV_* bits; OUT (room for 256
 * bytes) gets the reply and *OUT_LEN its length when ANX_WPA_EV_SEND is set. */
int anx_wpa_input(struct anx_wpa *w, const uint8_t *pkt, size_t len, uint8_t *out, size_t *out_len);
static inline const uint8_t *anx_wpa_tk(const struct anx_wpa *w) { return w->ptk + 32; }

/* exposed for the tests */
void anx_wpa_prf(const uint8_t *key, size_t key_len, const uint8_t *label, size_t label_len,
    const uint8_t *context, size_t context_len, uint8_t *output, size_t len);

#ifdef __cplusplus
}
#endif
#endif
