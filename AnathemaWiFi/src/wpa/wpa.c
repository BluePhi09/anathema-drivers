/*
 * Station side of the WPA2-PSK key agreement for the Anathema Wi-Fi backend.
 *
 * anx_wpa_prf(), derive_ptk(), key_mic(), check_mic() and key_decrypt() are ports of ieee80211_prf(),
 * ieee80211_derive_ptk(), ieee80211_eapol_key_mic(), ieee80211_eapol_key_check_mic() and
 * ieee80211_eapol_key_decrypt() from OpenBSD sys/net80211/ieee80211_crypto.c (rev 1.82), reduced to the
 * SHA1/descriptor-version-2 case. The message handling follows the shape of ieee80211_recv_4way_msg1/msg3 and
 * ieee80211_recv_rsn_group_msg1 in OpenBSD sys/net80211/ieee80211_pae_input.c and ieee80211_send_4way_msg2/msg4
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
#include "wpa.h"

/* EAPOL-Key packet offsets: 4 bytes of 802.1X header, then the key descriptor (struct ieee80211_eapol_key) */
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

/* Derive Pairwise Transient Key (PTK) (see 8.5.1.2), SHA1 AKMs only. */
static void derive_ptk(const uint8_t *pmk, const uint8_t *aa, const uint8_t *spa, const uint8_t *anonce,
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

	anx_wpa_prf(pmk, 32, (const uint8_t *)"Pairwise key expansion", 23 /* PRF uses \0 */, buf, sizeof buf,
	    ptk, 48);
}

/* Compute the Key MIC field of an EAPOL-Key frame with the KCK (descriptor version 2: HMAC-SHA1-128). */
static void key_mic(uint8_t *pkt, const uint8_t *kck)
{
	uint8_t digest[SHA1_DIGEST_LENGTH];
	HMAC_SHA1_CTX ctx;
	unsigned len = be16(pkt + K_LEN) + 4;

	HMAC_SHA1_Init(&ctx, kck, 16);
	HMAC_SHA1_Update(&ctx, pkt, len);
	HMAC_SHA1_Final(digest, &ctx);
	/* truncate HMAC-SHA1 to its 128 MSBs */
	memcpy(pkt + K_MIC, digest, 16);
}

/* Check the MIC of a received EAPOL-Key frame (in place; restores nothing). 0 when good. */
static int check_mic(uint8_t *pkt, const uint8_t *kck)
{
	uint8_t mic[16];
	int diff = 0;

	memcpy(mic, pkt + K_MIC, 16);
	memset(pkt + K_MIC, 0, 16);
	key_mic(pkt, kck);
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
}

void anx_wpa_reset(struct anx_wpa *w, const uint8_t aa[6])
{
	memcpy(w->aa, aa, 6);
	memset(w->anonce, 0, sizeof w->anonce);
	memset(w->ptk, 0, sizeof w->ptk);
	memset(w->tptk, 0, sizeof w->tptk);
	w->ptk_set = w->tptk_set = 0;
	w->replay = 0;
	w->replay_set = 0;
	memset(w->gtk, 0, sizeof w->gtk);
	w->gtk_len = w->gtk_idx = 0;
	memset(w->gtk_rsc, 0, sizeof w->gtk_rsc);
	w->done = 0;
}

/* an EAPOL-Key reply: header, INFO, REPLAY copied from the request, NONCE, DATA; MIC with KCK */
static size_t build_reply(const uint8_t *req, uint16_t info, const uint8_t *nonce, const uint8_t *data,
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
	key_mic(out, kck);
	return len;
}

/* the GTK KDE in decrypted key data: 0xdd len 00-0f-ac 01, key id byte, reserved, key */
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
			w->gtk_idx = d[6] & 3;
			w->gtk_len = klen;
			memcpy(w->gtk, d + 8, klen);
			memcpy(w->gtk_rsc, rsc, 8);
			return 0;
		}
		d += 2 + d[1];
	}
	return -1;
}

int anx_wpa_input(struct anx_wpa *w, const uint8_t *in, size_t len, uint8_t *out, size_t *out_len)
{
	uint8_t pkt[512];
	uint16_t info;
	uint64_t replay;
	size_t plen, dlen;

	if (len < K_DATA || in[K_TYPE] != 3 || in[K_DESC] != EAPOL_KEY_DESC_IEEE80211)
		return ANX_WPA_EV_IGNORED;
	plen = (size_t)be16(in + K_LEN) + 4;
	if (plen > len || plen > sizeof pkt || plen < K_DATA || K_DATA + (size_t)be16(in + K_PAYLEN) > plen)
		return ANX_WPA_EV_IGNORED;
	memcpy(pkt, in, plen);
	info = be16(pkt + K_INFO);
	replay = be64(pkt + K_REPLAY);
	if ((info & EAPOL_KEY_VERSION_MASK) != EAPOL_KEY_DESC_V2 || !(info & EAPOL_KEY_KEYACK))
		return ANX_WPA_EV_IGNORED;
	/* enforce monotonicity of the replay counter */
	if (w->replay_set && replay <= w->replay)
		return ANX_WPA_EV_IGNORED;

	if ((info & EAPOL_KEY_PAIRWISE) && !(info & EAPOL_KEY_KEYMIC)) {
		/* message 1 of 4: save ANonce, TPTK = CalcPTK(PMK, ANonce, SNonce), answer with message 2 */
		memcpy(w->anonce, pkt + K_NONCE, 32);
		derive_ptk(w->pmk, w->aa, w->spa, w->anonce, w->snonce, w->tptk);
		w->tptk_set = 1;
		*out_len = build_reply(pkt, EAPOL_KEY_DESC_V2 | EAPOL_KEY_PAIRWISE | EAPOL_KEY_KEYMIC, w->snonce,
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
		if (check_mic(pkt, w->tptk))
			return ANX_WPA_EV_BAD_MIC;
		if (key_decrypt(pkt, w->tptk + 16, &dlen))
			return ANX_WPA_EV_BAD_MIC;
		memcpy(w->ptk, w->tptk, 48);
		w->ptk_set = 1;
		w->replay = replay;
		w->replay_set = 1;
		if (parse_gtk(w, pkt + K_DATA, dlen, pkt + K_RSC) == 0)
			ev |= ANX_WPA_EV_INSTALL_GTK;
		*out_len = build_reply(pkt, EAPOL_KEY_DESC_V2 | EAPOL_KEY_PAIRWISE | EAPOL_KEY_KEYMIC | EAPOL_KEY_SECURE,
		    NULL, NULL, 0, w->ptk, out);
		w->done = 1;
		return ev | ANX_WPA_EV_SEND | ANX_WPA_EV_INSTALL_PTK | ANX_WPA_EV_DONE;
	}

	/* group key handshake message 1 (a GTK rekey) */
	if (!w->ptk_set || !(info & EAPOL_KEY_KEYMIC) || !(info & EAPOL_KEY_ENCRYPTED))
		return ANX_WPA_EV_IGNORED;
	if (check_mic(pkt, w->ptk))
		return ANX_WPA_EV_BAD_MIC;
	if (key_decrypt(pkt, w->ptk + 16, &dlen) || parse_gtk(w, pkt + K_DATA, dlen, pkt + K_RSC))
		return ANX_WPA_EV_IGNORED;
	w->replay = replay;
	w->replay_set = 1;
	*out_len = build_reply(pkt, EAPOL_KEY_DESC_V2 | EAPOL_KEY_KEYMIC | EAPOL_KEY_SECURE, NULL, NULL, 0, w->ptk,
	    out);
	return ANX_WPA_EV_SEND | ANX_WPA_EV_INSTALL_GTK;
}
