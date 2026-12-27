/*
 * Station side of the WPA2-PSK key agreement for the Anathema Wi-Fi backend.
 *
 * anx_wpa_prf(), derive_ptk(), key_mic(), check_mic() and key_decrypt() are ports of ieee80211_prf(),
 * ieee80211_derive_ptk(), ieee80211_eapol_key_mic(), ieee80211_eapol_key_check_mic() and
 * ieee80211_eapol_key_decrypt() from OpenBSD sys/net80211/ieee80211_crypto.c (rev 1.82), reduced to the
 * SHA1/descriptor-version-2 case. The message handling follows the shape of ieee80211_recv_4way_msg1/msg3 and
 * ieee80211_recv_rsn_group_msg1 (with ieee80211_must_update_group_key and the RSN element comparison) in OpenBSD
 * sys/net80211/ieee80211_pae_input.c (rev 1.40) and ieee80211_send_4way_msg2/msg4
 * in ieee80211_pae_output.c, rewritten for a flat buffer interface. The OpenBSD copyright and licence follow.
 *
 * Copyright (c) 2007,2008 Damien Bergamini <damien.bergamini@free.fr>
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
#include "../crypto/crypto.h"
#include "../crypto/cmac.h"
#include "wpa.h"
#include "sae.h"

/* EAPOL-Key packet offsets: 4 bytes of 802.1X header, then the key descriptor (struct ieee80211_eapol_key) */
enum { EL_RSN = 0x30, EL_RSNX = 244 };
enum {
	K_VERSION = 0, K_TYPE = 1, K_LEN = 2, K_DESC = 4, K_INFO = 5, K_KEYLEN = 7, K_REPLAY = 9, K_NONCE = 17,
	K_IV = 49, K_RSC = 65, K_MIC = 81, K_PAYLEN = 97, K_DATA = 99
};
#define EAPOL_KEY_DESC_V2	2
#define EAPOL_KEY_VERSION_MASK	0x0007
#define EAPOL_KEY_PAIRWISE	0x0008
#define EAPOL_KEY_INSTALL	0x0040
#define EAPOL_KEY_KEYACK	0x0080
#define EAPOL_KEY_KEYMIC	0x0100
#define EAPOL_KEY_SECURE	0x0200
#define EAPOL_KEY_ENCRYPTED	0x1000
#define EAPOL_KEY_DESC_IEEE80211 2

static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static void wbe16(uint8_t *p, uint16_t v) { p[0] = v >> 8; p[1] = v; }
static uint64_t be64(const uint8_t *p)
{
	uint64_t v = 0;
	for (int i = 0; i < 8; i++)
		v = v << 8 | p[i];
	return v;
}

int anx_wpa_pmk_from_passphrase(uint8_t pmk[32], const char *pass, const uint8_t *ssid, size_t ssid_len)
{
	size_t n = strlen(pass);

	if (n < 8 || n > 63 || ssid_len == 0 || ssid_len > 32)
		return -1;
	return pkcs5_pbkdf2(pass, n, ssid, ssid_len, pmk, 32, 4096);
}

/* SHA1-based Pseudo-Random Function (see 8.5.1.1). */
void anx_wpa_prf(const uint8_t *key, size_t key_len, const uint8_t *label, size_t label_len,
    const uint8_t *context, size_t context_len, uint8_t *output, size_t len)
{
	HMAC_SHA1_CTX ctx;
	uint8_t digest[SHA1_DIGEST_LENGTH];
	uint8_t count;

	for (count = 0; len != 0; count++) {
		HMAC_SHA1_Init(&ctx, key, key_len);
		HMAC_SHA1_Update(&ctx, label, label_len);
		HMAC_SHA1_Update(&ctx, context, context_len);
		HMAC_SHA1_Update(&ctx, &count, 1);
		if (len < SHA1_DIGEST_LENGTH) {
			HMAC_SHA1_Final(digest, &ctx);
			/* truncate HMAC-SHA1 to len bytes */
			memcpy(output, digest, len);
			break;
		}
		HMAC_SHA1_Final(output, &ctx);
		output += SHA1_DIGEST_LENGTH;
		len -= SHA1_DIGEST_LENGTH;
	}
	/* key material: the HMAC state holds the PMK-derived pads, digest a slice of the PTK */
	explicit_bzero(&ctx, sizeof ctx);
	explicit_bzero(digest, sizeof digest);
}

/* Derive Pairwise Transient Key (PTK) (see 8.5.1.2): with SHA1 for PSK, with the SHA-256 KDF for SAE. */
static void derive_ptk(int sae, const uint8_t *pmk, const uint8_t *aa, const uint8_t *spa, const uint8_t *anonce,
    const uint8_t *snonce, uint8_t ptk[48])
{
	uint8_t buf[2 * 6 + 2 * 32];
	int ret;

	/* Min(AA,SPA) || Max(AA,SPA) */
	ret = memcmp(aa, spa, 6) < 0;
	memcpy(&buf[0], ret ? aa : spa, 6);
	memcpy(&buf[6], ret ? spa : aa, 6);

	/* Min(ANonce,SNonce) || Max(ANonce,SNonce) */
	ret = memcmp(anonce, snonce, 32) < 0;
	memcpy(&buf[12], ret ? anonce : snonce, 32);
	memcpy(&buf[44], ret ? snonce : anonce, 32);

	if (sae)
		anx_kdf_sha256(pmk, 32, "Pairwise key expansion", buf, sizeof buf, ptk, 48);
	else
		anx_wpa_prf(pmk, 32, (const uint8_t *)"Pairwise key expansion", 23 /* PRF uses \0 */, buf, sizeof buf,
		    ptk, 48);
}

/* Compute the Key MIC field of an EAPOL-Key frame with the KCK (descriptor version 2: HMAC-SHA1-128; SAE, version 0: AES-128-CMAC). */
static void key_mic(int sae, uint8_t *pkt, const uint8_t *kck)
{
	uint8_t digest[SHA1_DIGEST_LENGTH];
	HMAC_SHA1_CTX ctx;
	unsigned len = be16(pkt + K_LEN) + 4;

	if (sae) {
		AES_CMAC_CTX cmac;

		AES_CMAC_Init(&cmac);
		AES_CMAC_SetKey(&cmac, kck);
		AES_CMAC_Update(&cmac, pkt, len);
		AES_CMAC_Final(pkt + K_MIC, &cmac);
		explicit_bzero(&cmac, sizeof cmac);
		return;
	}
	HMAC_SHA1_Init(&ctx, kck, 16);
	HMAC_SHA1_Update(&ctx, pkt, len);
	HMAC_SHA1_Final(digest, &ctx);
	/* truncate HMAC-SHA1 to its 128 MSBs */
	memcpy(pkt + K_MIC, digest, 16);
}

/* Check the MIC of a received EAPOL-Key frame (in place; restores nothing). 0 when good. */
static int check_mic(int sae, uint8_t *pkt, const uint8_t *kck)
{
	uint8_t mic[16];
	int diff = 0;

	memcpy(mic, pkt + K_MIC, 16);
	memset(pkt + K_MIC, 0, 16);
	key_mic(sae, pkt, kck);
	for (int i = 0; i < 16; i++)
		diff |= mic[i] ^ pkt[K_MIC + i];
	return diff != 0;
}

/* Decrypt the Key Data field with the KEK (AES key wrap); *LEN becomes the plaintext length. 0 when good. */
static int key_decrypt(uint8_t *pkt, const uint8_t *kek, size_t *outlen)
{
	aes_key_wrap_ctx ctx;
	uint16_t len = be16(pkt + K_PAYLEN);
	uint8_t *data = pkt + K_DATA;
	int r;

	/* Key Data Length must be a multiple of 8 */
	if (len < 16 + 8 || (len & 7) != 0)
		return 1;
	len -= 8;	/* AES Key Wrap adds 8 bytes */
	aes_key_wrap_set_key(&ctx, kek, 16);
	r = aes_key_unwrap(&ctx, data, data, len / 8);
	explicit_bzero(&ctx, sizeof ctx);
	*outlen = len;
	return r;
}

void anx_wpa_default_ie(struct anx_wpa *w)
{
	static const uint8_t ie[] = {
		0x30, 0x14, 0x01, 0x00,
		0x00, 0x0f, 0xac, 0x04,                 /* group: CCMP */
		0x01, 0x00, 0x00, 0x0f, 0xac, 0x04,     /* pairwise: CCMP */
		0x01, 0x00, 0x00, 0x0f, 0xac, 0x02,     /* AKM: PSK */
		0x00, 0x00,                             /* capabilities */
	};
	memcpy(w->ie, ie, sizeof ie);
	w->ie_len = sizeof ie;
	w->sae = 0;
}

void anx_wpa_pmf_ie(struct anx_wpa *w)
{
	static const uint8_t tail[] = {
		0x80, 0x00,                             /* capabilities: management frame protection capable */
		0x00, 0x00,                             /* no PMKID */
		0x00, 0x0f, 0xac, 0x06,                 /* group management frames: BIP-CMAC-128 */
	};

	anx_wpa_default_ie(w);
	memcpy(w->ie + w->ie_len - 2, tail, sizeof tail);
	w->ie_len += (int)sizeof tail - 2;
	w->ie[1] = (uint8_t)(w->ie_len - 2);
}

void anx_wpa_sae_ie(struct anx_wpa *w, int required, int h2e)
{
	static const uint8_t rsnx[] = { EL_RSNX, 1, 0x20 };     /* bit 5: SAE hash-to-element */

	anx_wpa_pmf_ie(w);
	w->ie[19] = 0x08;                       /* AKM: SAE */
	if (required)
		w->ie[20] |= 0x40;
	if (h2e) {
		memcpy(w->ie + w->ie_len, rsnx, sizeof rsnx);
		w->ie_len += (int)sizeof rsnx;
	}
	w->sae = 1;
}

/* the element ID in a list of elements, with its length in *N, or NULL */
static const uint8_t *find_el(uint8_t id, const uint8_t *d, size_t len, size_t *n)
{
	const uint8_t *e = d + len;

	while (d && e - d >= 2 && e - d >= 2 + d[1]) {
		if (d[0] == id) {
			*n = 2 + (size_t)d[1];
			return d;
		}
		d += 2 + d[1];
	}
	return NULL;
}

void anx_wpa_reset(struct anx_wpa *w, const uint8_t aa[6], const uint8_t *ap_ies, size_t ap_ies_len)
{
	const uint8_t *rsn;
	size_t n;

	memcpy(w->aa, aa, 6);
	memset(w->anonce, 0, sizeof w->anonce);
	explicit_bzero(w->ptk, sizeof w->ptk);
	explicit_bzero(w->tptk, sizeof w->tptk);
	w->ptk_set = w->tptk_set = 0;
	w->replay = 0;
	w->replay_set = 0;
	explicit_bzero(w->gtk, sizeof w->gtk);
	w->gtk_len = w->gtk_idx = 0;
	memset(w->gtk_rsc, 0, sizeof w->gtk_rsc);
	explicit_bzero(w->gtk_in, sizeof w->gtk_in);
	explicit_bzero(w->igtk, sizeof w->igtk);
	w->igtk_id = 0;
	w->ap_ie_len = 0;
	rsn = find_el(EL_RSN, ap_ies, ap_ies ? ap_ies_len : 0, &n);
	if (rsn) {
		memcpy(w->ap_ie, rsn, n);
		w->ap_ie_len = (int)n;
	}
	w->ap_xe_len = 0;
	rsn = find_el(EL_RSNX, ap_ies, ap_ies ? ap_ies_len : 0, &n);
	if (rsn) {
		memcpy(w->ap_xe, rsn, n);
		w->ap_xe_len = (int)n;
	}
	w->done = 0;
}

int anx_wpa_wants_snonce(const struct anx_wpa *w, const uint8_t *pkt, size_t len)
{
	uint16_t info;

	if (len < K_DATA || pkt[K_TYPE] != 3)
		return 0;
	info = be16(pkt + K_INFO);
	return (info & EAPOL_KEY_PAIRWISE) && !(info & EAPOL_KEY_KEYMIC) &&
	    (!w->tptk_set || memcmp(pkt + K_NONCE, w->anonce, 32) != 0);
}

/* an EAPOL-Key reply: header, INFO, REPLAY copied from the request, NONCE, DATA; MIC with KCK */
static size_t build_reply(int sae, const uint8_t *req, uint16_t info, const uint8_t *nonce, const uint8_t *data,
    size_t dlen, const uint8_t *kck, uint8_t *out)
{
	size_t len = K_DATA + dlen;

	memset(out, 0, len);
	out[K_VERSION] = req[K_VERSION] ? req[K_VERSION] : 1;
	out[K_TYPE] = 3;                        /* EAPOL-Key */
	wbe16(out + K_LEN, (uint16_t)(len - 4));
	out[K_DESC] = EAPOL_KEY_DESC_IEEE80211;
	wbe16(out + K_INFO, info);
	memcpy(out + K_REPLAY, req + K_REPLAY, 8);
	if (nonce)
		memcpy(out + K_NONCE, nonce, 32);
	wbe16(out + K_PAYLEN, (uint16_t)dlen);
	if (dlen)
		memcpy(out + K_DATA, data, dlen);
	key_mic(sae, out, kck);
	return len;
}

/*
 * The RSN elements of message 3 (ieee80211_recv_4way_msg3): the first must be, byte for byte, the one the AP put in
 * its beacon, or somebody rewrote the beacon to a weaker choice. A second one names the pairwise cipher to use
 * instead; we only have CCMP. 0 when good.
 */
static int check_ap_ie(const struct anx_wpa *w, const uint8_t *d, size_t len)
{
	static const uint8_t ccmp1[] = { 0x01, 0x00, 0x00, 0x0f, 0xac, 0x04 };  /* one pairwise cipher: CCMP */
	const uint8_t *e = d + len, *r;
	size_t n;

	r = find_el(EL_RSN, d, len, &n);
	if (!r || !w->ap_ie_len || n != (size_t)w->ap_ie_len || memcmp(r, w->ap_ie, n) != 0)
		return -1;
	r = find_el(EL_RSN, r + n, (size_t)(e - (r + n)), &n);
	if (r && (n < 8 + sizeof ccmp1 || memcmp(r + 8, ccmp1, sizeof ccmp1) != 0))
		return -1;
	/* the same for the element that offers hash-to-element: taken out of the beacon, we would have done without it */
	if (w->sae) {
		r = find_el(EL_RSNX, d, len, &n);
		if (!r)
			n = 0;
		if (n != (size_t)w->ap_xe_len || (r && memcmp(r, w->ap_xe, n) != 0))
			return -1;
	}
	return 0;
}

/*
 * The GTK KDE in decrypted key data: 0xdd len 00-0f-ac 01, key id byte, reserved, key. Returns -1 without a good one,
 * 1 for a new key (in w->gtk, to be installed), 0 for the key that is in use already under this id: installing it
 * again would set its receive counter back, so that old broadcast frames pass a second time (CVE-2017-13080;
 * ieee80211_must_update_group_key).
 */
static int parse_gtk(struct anx_wpa *w, const uint8_t *d, size_t n, const uint8_t *rsc)
{
	const uint8_t *e = d + n;

	while (d + 2 <= e) {
		if (d[0] == 0xdd && d[1] == 0 )         /* padding */
			break;
		if (d + 2 + d[1] > e)
			break;
		if (d[0] == 0xdd && d[1] >= 6 + 5 && d[2] == 0x00 && d[3] == 0x0f && d[4] == 0xac && d[5] == 1) {
			int klen = d[1] - 6;

			/* a CCMP group key is 16 bytes (32 for TKIP); anything shorter would be installed padded with zeros */
			if (klen < 16 || klen > 32)
				return -1;
			int id = d[6] & 3;
			if (w->gtk_in[id].len == klen && !memcmp(w->gtk_in[id].key, d + 8, klen))
				return 0;
			w->gtk_in[id].len = klen;
			memcpy(w->gtk_in[id].key, d + 8, klen);
			w->gtk_idx = id;
			w->gtk_len = klen;
			memcpy(w->gtk, d + 8, klen);
			memcpy(w->gtk_rsc, rsc, 8);
			return 1;
		}
		d += 2 + d[1];
	}
	return -1;
}

/* the IGTK KDE: 0xdd 28 00-0f-ac 09, key id (2), packet number (6), key (16). 1 when there is a valid one. Whether it is
 * in use already is for anx_pmf_set_igtk() to say: it holds the counters */
static int parse_igtk(struct anx_wpa *w, const uint8_t *d, size_t n)
{
	const uint8_t *e = d + n;

	while (d + 2 <= e && !(d[0] == 0xdd && d[1] == 0) && d + 2 + d[1] <= e) {
		if (d[0] == 0xdd && d[1] == 4 + 24 && d[2] == 0x00 && d[3] == 0x0f && d[4] == 0xac && d[5] == 9) {
			w->igtk_id = d[6] | d[7] << 8;
			memcpy(w->igtk_ipn, d + 8, 6);
			memcpy(w->igtk, d + 14, 16);
			return w->igtk_id == 4 || w->igtk_id == 5;
		}
		d += 2 + d[1];
	}
	return 0;
}

int anx_wpa_input(struct anx_wpa *w, const uint8_t *in, size_t len, uint8_t *out, size_t *out_len)
{
	uint8_t pkt[512];
	uint16_t info;
	uint64_t replay;
	size_t plen, dlen;
	int newkey;
	const uint16_t version = w->sae ? 0 : EAPOL_KEY_DESC_V2;   /* 0: the AKM names the MIC */

	if (len < K_DATA || in[K_TYPE] != 3 || in[K_DESC] != EAPOL_KEY_DESC_IEEE80211)
		return ANX_WPA_EV_IGNORED;
	plen = (size_t)be16(in + K_LEN) + 4;
	if (plen > len || plen > sizeof pkt || plen < K_DATA || K_DATA + (size_t)be16(in + K_PAYLEN) > plen)
		return ANX_WPA_EV_IGNORED;
	memcpy(pkt, in, plen);
	info = be16(pkt + K_INFO);
	replay = be64(pkt + K_REPLAY);
	if ((info & EAPOL_KEY_VERSION_MASK) != version || !(info & EAPOL_KEY_KEYACK))
		return ANX_WPA_EV_IGNORED;
	/* enforce monotonicity of the replay counter */
	if (w->replay_set && replay <= w->replay)
		return ANX_WPA_EV_IGNORED;

	if ((info & EAPOL_KEY_PAIRWISE) && !(info & EAPOL_KEY_KEYMIC)) {
		/* message 1 of 4: save ANonce, TPTK = CalcPTK(PMK, ANonce, SNonce), answer with message 2 */
		memcpy(w->anonce, pkt + K_NONCE, 32);
		derive_ptk(w->sae, w->pmk, w->aa, w->spa, w->anonce, w->snonce, w->tptk);
		w->tptk_set = 1;
		*out_len = build_reply(w->sae, pkt, version | EAPOL_KEY_PAIRWISE | EAPOL_KEY_KEYMIC, w->snonce,
		    w->ie, (size_t)w->ie_len, w->tptk, out);
		/* message 1 carries no MIC: the replay counter is only taken in with message 3 */
		return ANX_WPA_EV_SEND;
	}

	if (info & EAPOL_KEY_PAIRWISE) {
		/* message 3 of 4 */
		int ev = 0;

		if (!w->tptk_set || !(info & EAPOL_KEY_INSTALL) || !(info & EAPOL_KEY_ENCRYPTED))
			return ANX_WPA_EV_IGNORED;
		if (memcmp(pkt + K_NONCE, w->anonce, 32) != 0)
			return ANX_WPA_EV_IGNORED;
		if (check_mic(w->sae, pkt, w->tptk))
			return ANX_WPA_EV_BAD_MIC;
		if (key_decrypt(pkt, w->tptk + 16, &dlen))
			return ANX_WPA_EV_BAD_MIC;
		if (check_ap_ie(w, pkt + K_DATA, dlen))
			return ANX_WPA_EV_BAD_IE;
		/* the AP repeats message 3 when message 4 did not reach it. Answer, but do not install the same pairwise key
		 * again: that would start its packet numbers over (key reinstallation, CVE-2017-13077) */
		if (!w->ptk_set || memcmp(w->ptk, w->tptk, 48) != 0)
			ev |= ANX_WPA_EV_INSTALL_PTK;
		memcpy(w->ptk, w->tptk, 48);
		w->ptk_set = 1;
		w->replay = replay;
		w->replay_set = 1;
		if (parse_gtk(w, pkt + K_DATA, dlen, pkt + K_RSC) == 1)
			ev |= ANX_WPA_EV_INSTALL_GTK;
		if (parse_igtk(w, pkt + K_DATA, dlen))
			ev |= ANX_WPA_EV_INSTALL_IGTK;
		*out_len = build_reply(w->sae, pkt, version | EAPOL_KEY_PAIRWISE | EAPOL_KEY_KEYMIC | EAPOL_KEY_SECURE,
		    NULL, NULL, 0, w->ptk, out);
		w->done = 1;
		return ev | ANX_WPA_EV_SEND | ANX_WPA_EV_DONE;
	}

	/* group key handshake message 1 (a GTK rekey) */
	if (!w->ptk_set || !(info & EAPOL_KEY_KEYMIC) || !(info & EAPOL_KEY_ENCRYPTED))
		return ANX_WPA_EV_IGNORED;
	if (check_mic(w->sae, pkt, w->ptk))
		return ANX_WPA_EV_BAD_MIC;
	if (key_decrypt(pkt, w->ptk + 16, &dlen))
		return ANX_WPA_EV_IGNORED;
	newkey = parse_gtk(w, pkt + K_DATA, dlen, pkt + K_RSC);
	if (newkey < 0)
		return ANX_WPA_EV_IGNORED;
	w->replay = replay;
	w->replay_set = 1;
	*out_len = build_reply(w->sae, pkt, version | EAPOL_KEY_KEYMIC | EAPOL_KEY_SECURE, NULL, NULL, 0, w->ptk,
	    out);
	return ANX_WPA_EV_SEND | (newkey ? ANX_WPA_EV_INSTALL_GTK : 0) |
	    (parse_igtk(w, pkt + K_DATA, dlen) ? ANX_WPA_EV_INSTALL_IGTK : 0);
}
