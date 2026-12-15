/* Host test of the crypto and the WPA2 station logic: published test vectors, then a full 4-way handshake
 * against a small authenticator written here from IEEE 802.11-2016 12.7.6.
 * SPDX-License-Identifier: BSD-3-Clause */
#include <stdio.h>
#include <stdlib.h>
#include "../src/crypto/crypto.h"
#include "../src/wpa/wpa.h"

static int fails;
static void hex(const char *what, const uint8_t *p, size_t n, const char *want)
{
	char got[256] = "";
	for (size_t i = 0; i < n; i++)
		sprintf(got + 2 * i, "%02x", p[i]);
	int ok = strcmp(got, want) == 0;
	printf("%s %s\n", ok ? "ok  " : "FAIL", what);
	if (!ok) {
		printf("  got  %s\n  want %s\n", got, want);
		fails++;
	}
}

static void check(int ok, const char *what, int ev)
{
	printf("%s %s (ev 0x%x)\n", ok ? "ok  " : "FAIL", what, ev);
	if (!ok)
		fails++;
}

/* the authenticator's side: key data (padded, wrapped with the KEK) in an EAPOL-Key packet with a good MIC */
static size_t ap_packet(uint8_t pkt[512], const uint8_t ptk[48], uint16_t info, uint8_t replay, const uint8_t *anonce,
    const uint8_t *kd, size_t n)
{
	uint8_t pad[256], d[20];
	aes_key_wrap_ctx c;
	HMAC_SHA1_CTX h;

	memset(pad, 0, sizeof pad);
	memcpy(pad, kd, n);
	if (n % 8 || n < 16) {
		pad[n++] = 0xdd;
		while (n % 8 || n < 16)
			n++;
	}
	memset(pkt, 0, 512);
	aes_key_wrap_set_key(&c, ptk + 16, 16);
	aes_key_wrap(&c, pad, n / 8, pkt + 99);
	n += 8;
	pkt[0] = 2; pkt[1] = 3; pkt[2] = (uint8_t)((95 + n) >> 8); pkt[3] = (uint8_t)(95 + n); pkt[4] = 2;
	pkt[5] = (uint8_t)(info >> 8); pkt[6] = (uint8_t)info;
	pkt[8] = 16; pkt[16] = replay;
	if (anonce)
		memcpy(pkt + 17, anonce, 32);
	pkt[97] = (uint8_t)(n >> 8); pkt[98] = (uint8_t)n;
	HMAC_SHA1_Init(&h, ptk, 16); HMAC_SHA1_Update(&h, pkt, 99 + n); HMAC_SHA1_Final(d, &h);
	memcpy(pkt + 81, d, 16);
	return 99 + n;
}
static size_t gtk_kde(uint8_t *kd, int id, const uint8_t *key, int klen)
{
	const uint8_t h[8] = {0xdd, (uint8_t)(6 + klen), 0x00, 0x0f, 0xac, 1, (uint8_t)id, 0};
	memcpy(kd, h, 8);
	memcpy(kd + 8, key, klen);
	return 8 + klen;
}
#define INFO_MSG3  0x13ca      /* v2, pairwise, install, ack, MIC, secure, encrypted */
#define INFO_GROUP 0x1382      /* v2, ack, MIC, secure, encrypted */

/* station W through messages 1 and 2 with an AP whose beacon had the elements IES; PTK: the AP's keys */
static const uint8_t aa[6] = {2, 0, 0, 0, 0, 1}, spa[6] = {0x52, 0x54, 0, 0x12, 0x34, 0x56};
static const uint8_t ap_rsn[22] = {0x30, 20, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 2, 0x0c, 0};
static void start(struct anx_wpa *w, const uint8_t *ies, size_t n, uint8_t anonce[32], uint8_t ptk[48], uint8_t msg2[256],
    size_t *msg2len)
{
	uint8_t pkt[256] = {0}, buf[2 * 6 + 64];
	int ev;

	memset(w, 0, sizeof *w);
	anx_wpa_pmk_from_passphrase(w->pmk, "anathema", (const uint8_t *)"anathema", 8);
	memcpy(w->spa, spa, 6);
	for (int i = 0; i < 32; i++) { w->snonce[i] = 0x40 + i; anonce[i] = 0x90 - i; }
	anx_wpa_default_ie(w);
	anx_wpa_reset(w, aa, ies, n);
	pkt[0] = 2; pkt[1] = 3; pkt[2] = 0; pkt[3] = 95; pkt[4] = 2; pkt[5] = 0x00; pkt[6] = 0x8a;
	pkt[8] = 16; pkt[16] = 1; memcpy(pkt + 17, anonce, 32);
	check(anx_wpa_wants_snonce(w, pkt, 99) == 1, "message 1 with a new ANonce wants an SNonce", 0);
	ev = anx_wpa_input(w, pkt, 99, msg2, msg2len);
	check(ev == ANX_WPA_EV_SEND, "message 1 -> message 2", ev);
	check(anx_wpa_wants_snonce(w, pkt, 99) == 0, "message 1 repeated keeps the SNonce", 0);
	memcpy(buf, aa, 6); memcpy(buf + 6, spa, 6);     /* aa < spa */
	memcpy(buf + 12, w->snonce, 32); memcpy(buf + 44, anonce, 32);   /* snonce (0x40..) < anonce (0x90..) */
	anx_wpa_prf(w->pmk, 32, (const uint8_t *)"Pairwise key expansion", 23, buf, 76, ptk, 48);
}

int main(void)
{
	uint8_t out[64];

	/* RFC 2202 test case 1 */
	{
		HMAC_SHA1_CTX c;
		uint8_t k[20];
		memset(k, 0x0b, 20);
		HMAC_SHA1_Init(&c, k, 20);
		HMAC_SHA1_Update(&c, (const uint8_t *)"Hi There", 8);
		HMAC_SHA1_Final(out, &c);
		hex("HMAC-SHA1 (RFC 2202 #1)", out, 20, "b617318655057264e28bc0b6fb378c8ef146be00");
	}
	/* IEEE 802.11-2016 J.4.2: passphrase "password", SSID "IEEE" */
	anx_wpa_pmk_from_passphrase(out, "password", (const uint8_t *)"IEEE", 4);
	hex("PBKDF2 PSK (802.11 J.4.2)", out, 32, "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e");
	/* RFC 3394 4.1 */
	{
		aes_key_wrap_ctx c;
		const uint8_t kek[16] = {0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15};
		const uint8_t key[16] = {0x00,0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff};
		uint8_t back[16];
		aes_key_wrap_set_key(&c, kek, 16);
		aes_key_wrap(&c, key, 2, out);
		hex("AES key wrap (RFC 3394 4.1)", out, 24, "1fa68b0a8112b447aef34bd8fb5a7b829d3e862371d2cfe5");
		int r = aes_key_unwrap(&c, out, back, 2);
		hex("AES key unwrap", back, 16, "00112233445566778899aabbccddeeff");
		if (r) { printf("FAIL unwrap integrity\n"); fails++; }
	}
	/* PMK of a test network (printed, for the log) */
	anx_wpa_pmk_from_passphrase(out, "anathema", (const uint8_t *)"anathema", 8);
	printf("info anathema PMK ");
	for (int i = 0; i < 32; i++) printf("%02x", out[i]);
	printf("\n");

	/* a 4-way handshake against a minimal authenticator */
	{
		struct anx_wpa w;
		uint8_t pkt[512], reply[256], ptk[48], anonce[32], gtk[16], gtk2[16], kd[128], beacon[64];
		size_t rlen = 0, n, len, bn = 0;
		const int keys = ANX_WPA_EV_INSTALL_PTK | ANX_WPA_EV_INSTALL_GTK;
		int ev;

		for (int i = 0; i < 16; i++) { gtk[i] = 0xa0 + i; gtk2[i] = 0x30 + i; }
		/* the beacon: SSID, rates, then the RSN element */
		memcpy(beacon, "\x00\x08" "anathema" "\x01\x01\x82", 13); bn = 13;
		memcpy(beacon + bn, ap_rsn, sizeof ap_rsn); bn += sizeof ap_rsn;
		start(&w, beacon, bn, anonce, ptk, reply, &rlen);
		{
			uint8_t m[256], mic[16], d[20];
			HMAC_SHA1_CTX c;
			memcpy(m, reply, rlen); memcpy(mic, m + 81, 16); memset(m + 81, 0, 16);
			HMAC_SHA1_Init(&c, ptk, 16); HMAC_SHA1_Update(&c, m, rlen); HMAC_SHA1_Final(d, &c);
			check(memcmp(d, mic, 16) == 0 && rlen == 99 + 22 && !memcmp(reply + 99, w.ie, 22), "message 2 MIC and RSN element", 0);
		}
		memcpy(kd, ap_rsn, sizeof ap_rsn);
		n = sizeof ap_rsn + gtk_kde(kd + sizeof ap_rsn, 1, gtk, 16);
		len = ap_packet(pkt, ptk, INFO_MSG3, 2, anonce, kd, n);
		ev = anx_wpa_input(&w, pkt, len, reply, &rlen);
		check(ev == (ANX_WPA_EV_SEND | keys | ANX_WPA_EV_DONE), "message 3 -> message 4, keys", ev);
		check(!memcmp(anx_wpa_tk(&w), ptk + 32, 16) && !memcmp(w.gtk, gtk, 16) && w.gtk_idx == 1 && w.gtk_len == 16,
		    "TK and GTK match the authenticator's", 0);
		ev = anx_wpa_input(&w, pkt, len, reply, &rlen);
		check(ev == ANX_WPA_EV_IGNORED, "replayed message 3 ignored", ev);

		/* CVE-2017-13077/13080: message 4 was lost, the AP sends message 3 again with the next replay counter. It is
		 * answered, and neither key is installed a second time */
		len = ap_packet(pkt, ptk, INFO_MSG3, 3, anonce, kd, n);
		rlen = 0;
		ev = anx_wpa_input(&w, pkt, len, reply, &rlen);
		check((ev & ANX_WPA_EV_SEND) && rlen == 99 && reply[16] == 3, "repeated message 3 is answered", ev);
		check(!(ev & ANX_WPA_EV_INSTALL_PTK), "repeated message 3 does not install the pairwise key again", ev);
		check(!(ev & ANX_WPA_EV_INSTALL_GTK), "repeated message 3 does not install the group key again", ev);

		/* a new group key, then the same message again (message 2 was lost), then a key that is too short */
		len = ap_packet(pkt, ptk, INFO_GROUP, 4, NULL, kd, gtk_kde(kd, 2, gtk2, 16));
		ev = anx_wpa_input(&w, pkt, len, reply, &rlen);
		check(ev == (ANX_WPA_EV_SEND | ANX_WPA_EV_INSTALL_GTK) && !memcmp(w.gtk, gtk2, 16) && w.gtk_idx == 2,
		    "group rekey with a 16-byte GTK installed", ev);
		len = ap_packet(pkt, ptk, INFO_GROUP, 5, NULL, kd, gtk_kde(kd, 2, gtk2, 16));
		ev = anx_wpa_input(&w, pkt, len, reply, &rlen);
		check(ev == ANX_WPA_EV_SEND, "repeated group message answered, the key not installed again", ev);
		/* the first key once more under its own id: in use, not new */
		len = ap_packet(pkt, ptk, INFO_GROUP, 6, NULL, kd, gtk_kde(kd, 1, gtk, 16));
		ev = anx_wpa_input(&w, pkt, len, reply, &rlen);
		check(ev == ANX_WPA_EV_SEND, "the other group key in use not installed again either", ev);
		len = ap_packet(pkt, ptk, INFO_GROUP, 7, NULL, kd, gtk_kde(kd, 2, gtk, 5));
		ev = anx_wpa_input(&w, pkt, len, reply, &rlen);
		check(ev == ANX_WPA_EV_IGNORED && !memcmp(w.gtk, gtk2, 16) && w.gtk_len == 16, "group rekey with a 5-byte GTK refused", ev);
		len = ap_packet(pkt, ptk, INFO_GROUP, 8, NULL, kd, gtk_kde(kd, 1, gtk2, 16));
		ev = anx_wpa_input(&w, pkt, len, reply, &rlen);
		check(ev == (ANX_WPA_EV_SEND | ANX_WPA_EV_INSTALL_GTK) && w.gtk_idx == 1, "a new key under the old id is installed", ev);

		/* message 3's RSN element against the beacon's (a rewritten beacon: here its capabilities, or a group cipher) */
		for (int k = 0; k < 5; k++) {
			static const char *const what[] = { "the same RSN element accepted", "other RSN capabilities refused",
			    "another group cipher in the beacon refused", "a beacon without an RSN element refused",
			    "message 3 without an RSN element refused" };
			uint8_t b[64];
			size_t m = bn;
			memcpy(b, beacon, bn);
			if (k == 1) b[bn - 2] ^= 0x80;
			if (k == 2) b[13 + 7] = 2;                /* TKIP */
			if (k == 3) m = 13;
			start(&w, b, m, anonce, ptk, reply, &rlen);
			memcpy(kd, ap_rsn, sizeof ap_rsn);
			size_t o = k == 4 ? 0 : sizeof ap_rsn;
			len = ap_packet(pkt, ptk, INFO_MSG3, 2, anonce, kd, o + gtk_kde(kd + o, 1, gtk, 16));
			ev = anx_wpa_input(&w, pkt, len, reply, &rlen);
			check(k ? ev == ANX_WPA_EV_BAD_IE && !w.done && !w.ptk_set : (ev & keys) == keys, what[k], ev);
		}
		/* a second RSN element: the pairwise cipher to use; CCMP is fine, TKIP is not */
		for (int k = 0; k < 2; k++) {
			start(&w, beacon, bn, anonce, ptk, reply, &rlen);
			memcpy(kd, ap_rsn, sizeof ap_rsn);
			memcpy(kd + 22, ap_rsn, sizeof ap_rsn);
			if (k) kd[22 + 13] = 2;
			len = ap_packet(pkt, ptk, INFO_MSG3, 2, anonce, kd, 44 + gtk_kde(kd + 44, 1, gtk, 16));
			ev = anx_wpa_input(&w, pkt, len, reply, &rlen);
			check(k ? ev == ANX_WPA_EV_BAD_IE : (ev & keys) == keys, k ? "second RSN element with TKIP refused" :
			    "second RSN element with CCMP accepted", ev);
		}
		/* a rekey: a new ANonce makes a new pairwise key, which is installed */
		start(&w, beacon, bn, anonce, ptk, reply, &rlen);
		memcpy(kd, ap_rsn, sizeof ap_rsn);
		n = 22 + gtk_kde(kd + 22, 1, gtk, 16);
		len = ap_packet(pkt, ptk, INFO_MSG3, 2, anonce, kd, n);
		anx_wpa_input(&w, pkt, len, reply, &rlen);
		{
			uint8_t buf[76];
			anonce[0] ^= 0xff;                      /* 0x6f.., still above the SNonce */
			memset(pkt, 0, sizeof pkt);
			pkt[0] = 2; pkt[1] = 3; pkt[3] = 95; pkt[4] = 2; pkt[6] = 0x8a; pkt[8] = 16; pkt[16] = 3;
			memcpy(pkt + 17, anonce, 32);
			anx_wpa_input(&w, pkt, 99, reply, &rlen);
			memcpy(buf, aa, 6); memcpy(buf + 6, spa, 6);
			memcpy(buf + 12, w.snonce, 32); memcpy(buf + 44, anonce, 32);
			anx_wpa_prf(w.pmk, 32, (const uint8_t *)"Pairwise key expansion", 23, buf, 76, ptk, 48);
			len = ap_packet(pkt, ptk, INFO_MSG3, 4, anonce, kd, n);
			ev = anx_wpa_input(&w, pkt, len, reply, &rlen);
			check((ev & keys) == ANX_WPA_EV_INSTALL_PTK && !memcmp(anx_wpa_tk(&w), ptk + 32, 16),
			    "pairwise rekey installs the new key, not the old group key", ev);
		}
	}
	printf(fails ? "%d FAILED\n" : "all passed\n", fails);
	return fails != 0;
}
