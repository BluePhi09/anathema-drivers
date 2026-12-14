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
		const uint8_t aa[6] = {2, 0, 0, 0, 0, 1}, spa[6] = {0x52, 0x54, 0, 0x12, 0x34, 0x56};
		uint8_t pkt[256] = {0}, reply[256], ptk[48], anonce[32], gtk[16], buf[2 * 6 + 64];
		size_t rlen = 0;
		int ev;

		memset(&w, 0, sizeof w);
		anx_wpa_pmk_from_passphrase(w.pmk, "anathema", (const uint8_t *)"anathema", 8);
		memcpy(w.spa, spa, 6);
		for (int i = 0; i < 32; i++) { w.snonce[i] = 0x40 + i; anonce[i] = 0x90 - i; }
		for (int i = 0; i < 16; i++) gtk[i] = 0xa0 + i;
		anx_wpa_default_ie(&w);
		anx_wpa_reset(&w, aa);
		/* message 1 */
		pkt[0] = 2; pkt[1] = 3; pkt[2] = 0; pkt[3] = 95; pkt[4] = 2; pkt[5] = 0x00; pkt[6] = 0x8a;
		pkt[8] = 16; pkt[16] = 1; memcpy(pkt + 17, anonce, 32);
		ev = anx_wpa_input(&w, pkt, 99, reply, &rlen);
		printf("%s message 1 -> message 2 (ev 0x%x, %zu bytes)\n", ev == ANX_WPA_EV_SEND ? "ok  " : "FAIL", ev, rlen);
		if (ev != ANX_WPA_EV_SEND) fails++;
		/* authenticator: PTK from its side, check message 2's MIC */
		memcpy(buf, aa, 6); memcpy(buf + 6, spa, 6);     /* aa < spa */
		memcpy(buf + 12, w.snonce, 32); memcpy(buf + 44, anonce, 32);   /* snonce (0x40..) < anonce (0x90..) */
		anx_wpa_prf(w.pmk, 32, (const uint8_t *)"Pairwise key expansion", 23, buf, 76, ptk, 48);
		{
			uint8_t m[256], mic[16], d[20];
			HMAC_SHA1_CTX c;
			memcpy(m, reply, rlen); memcpy(mic, m + 81, 16); memset(m + 81, 0, 16);
			HMAC_SHA1_Init(&c, ptk, 16); HMAC_SHA1_Update(&c, m, rlen); HMAC_SHA1_Final(d, &c);
			int ok = memcmp(d, mic, 16) == 0 && rlen == 99 + 22 && !memcmp(reply + 99, w.ie, 22);
			printf("%s message 2 MIC and RSN element\n", ok ? "ok  " : "FAIL");
			if (!ok) fails++;
		}
		/* message 3: GTK KDE wrapped with the KEK */
		{
			uint8_t kd[32] = {0xdd, 22, 0x00, 0x0f, 0xac, 1, 1, 0}, wrapped[40], d[20];
			aes_key_wrap_ctx c;
			HMAC_SHA1_CTX h;
			memcpy(kd + 8, gtk, 16);
			kd[24] = 0xdd;                          /* pad to 32 */
			aes_key_wrap_set_key(&c, ptk + 16, 16);
			aes_key_wrap(&c, kd, 4, wrapped);
			memset(pkt, 0, sizeof pkt);
			pkt[0] = 2; pkt[1] = 3; pkt[2] = 0; pkt[3] = 95 + 40; pkt[4] = 2; pkt[5] = 0x13; pkt[6] = 0xca;
			pkt[8] = 16; pkt[16] = 2; memcpy(pkt + 17, anonce, 32); pkt[98] = 40; memcpy(pkt + 99, wrapped, 40);
			HMAC_SHA1_Init(&h, ptk, 16); HMAC_SHA1_Update(&h, pkt, 139); HMAC_SHA1_Final(d, &h);
			memcpy(pkt + 81, d, 16);
		}
		ev = anx_wpa_input(&w, pkt, 139, reply, &rlen);
		int want = ANX_WPA_EV_SEND | ANX_WPA_EV_INSTALL_PTK | ANX_WPA_EV_INSTALL_GTK | ANX_WPA_EV_DONE;
		printf("%s message 3 -> message 4, keys (ev 0x%x)\n", ev == want ? "ok  " : "FAIL", ev);
		if (ev != want) fails++;
		int ok = !memcmp(anx_wpa_tk(&w), ptk + 32, 16) && !memcmp(w.gtk, gtk, 16) && w.gtk_idx == 1 && w.gtk_len == 16;
		printf("%s TK and GTK match the authenticator's\n", ok ? "ok  " : "FAIL");
		if (!ok) fails++;
		/* a replay of message 3 is ignored */
		ev = anx_wpa_input(&w, pkt, 139, reply, &rlen);
		printf("%s replayed message 3 ignored\n", ev == ANX_WPA_EV_IGNORED ? "ok  " : "FAIL");
		if (ev != ANX_WPA_EV_IGNORED) fails++;
		/* group key handshake message 1 with a GTK KDE of klen bytes (replay counter rc): a 16-byte key is
		 * installed, a short one is refused and leaves the installed key alone */
		for (int round = 0; round < 2; round++) {
			int klen = round ? 5 : 16;
			uint8_t kd[32] = {0xdd, (uint8_t)(6 + klen), 0x00, 0x0f, 0xac, 1, 2, 0}, wrapped[40], d[20], ng[16];
			aes_key_wrap_ctx c;
			HMAC_SHA1_CTX h;
			for (int i = 0; i < 16; i++) ng[i] = (uint8_t)(0x30 + i + round);
			memcpy(kd + 8, ng, klen);
			kd[8 + klen] = 0xdd;                    /* padding */
			size_t kn = (8 + klen + 1 + 7) & ~7u;
			aes_key_wrap_set_key(&c, ptk + 16, 16);
			aes_key_wrap(&c, kd, kn / 8, wrapped);
			memset(pkt, 0, sizeof pkt);
			pkt[0] = 2; pkt[1] = 3; pkt[2] = 0; pkt[3] = (uint8_t)(95 + kn + 8); pkt[4] = 2; pkt[5] = 0x13; pkt[6] = 0x82;
			pkt[8] = 16; pkt[16] = (uint8_t)(3 + round); pkt[98] = (uint8_t)(kn + 8); memcpy(pkt + 99, wrapped, kn + 8);
			HMAC_SHA1_Init(&h, ptk, 16); HMAC_SHA1_Update(&h, pkt, 99 + kn + 8); HMAC_SHA1_Final(d, &h);
			memcpy(pkt + 81, d, 16);
			uint8_t before[32];
			memcpy(before, w.gtk, sizeof before);
			ev = anx_wpa_input(&w, pkt, 99 + kn + 8, reply, &rlen);
			if (!round) {
				ok = ev == (ANX_WPA_EV_SEND | ANX_WPA_EV_INSTALL_GTK) && !memcmp(w.gtk, ng, 16) && w.gtk_idx == 2;
				printf("%s group rekey with a 16-byte GTK installed (ev 0x%x)\n", ok ? "ok  " : "FAIL", ev);
			} else {
				ok = ev == ANX_WPA_EV_IGNORED && !memcmp(w.gtk, before, sizeof before) && w.gtk_len == 16;
				printf("%s group rekey with a 5-byte GTK refused (ev 0x%x)\n", ok ? "ok  " : "FAIL", ev);
			}
			if (!ok) fails++;
		}
	}
	printf(fails ? "%d FAILED\n" : "all passed\n", fails);
	return fails != 0;
}
