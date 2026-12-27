// clang++ -std=gnu++17 -fsanitize=address,undefined -I ../include -I ../../AnathemaWiFi/include test_join_key.cpp && ./a.out
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "../include/join_key.h"
static int bad;
#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); bad = 1; } } while (0)
static bool has(const WiFiJoinParams &p, const char *s) { return memmem(&p, sizeof p, s, strlen(s)) != nullptr; }
int main()
{
	uint8_t key[kWiFiMaxPassphrase], pmk[32], none[32] = {};
	const char *pw = "correct horse";
	const uint32_t n = (uint32_t)strlen(pw);
	memset(pmk, 0xa5, sizeof pmk);
	auto set = [&](const char *s) { memset(key, 0, sizeof key); memcpy(key, s, strlen(s)); };

	{ WiFiJoinParams p{}; CHECK(anxJoinKeyPSK(p, 6, 32, pmk, 0, none) && p.hasPMK && !memcmp(p.pmk, pmk, 32)); }
	{ WiFiJoinParams p{}; CHECK(!anxJoinKeyPSK(p, 6, 31, pmk, 0, none) && !p.hasPMK); }
	set(pw);
	{ WiFiJoinParams p{}; CHECK(anxJoinKeyPSK(p, 10, n, key, 32, pmk) && p.hasPMK && !memcmp(p.pmk, pmk, 32)); CHECK(!has(p, pw)); }
	/* no finished key, or an empty one: the password */
	{ WiFiJoinParams p{}; CHECK(anxJoinKeyPSK(p, 10, n, key, 0, pmk) && !p.hasPMK && !strcmp(p.passphrase, pw)); }
	{ WiFiJoinParams p{}; CHECK(anxJoinKeyPSK(p, 10, n, key, 32, none) && !p.hasPMK && !strcmp(p.passphrase, pw)); }
	{ WiFiJoinParams p{}; memset(key, 'x', sizeof key); CHECK(anxJoinKeyPSK(p, 10, 63, key, 0, none) && strlen(p.passphrase) == 63); }
	const uint32_t wrong[] = { 0, 7, 64, 0x80000000u, 0xffffffffu };
	for (uint32_t l : wrong) { WiFiJoinParams p{}; CHECK(!anxJoinKeyPSK(p, 10, l, key, 0, none) && !p.hasPMK && !p.passphrase[0]); }
	key[3] = 0; { WiFiJoinParams p{}; CHECK(!anxJoinKeyPSK(p, 10, 12, key, 0, none) && !p.passphrase[0]); }
	key[3] = 200; { WiFiJoinParams p{}; CHECK(!anxJoinKeyPSK(p, 10, 12, key, 0, none) && !p.passphrase[0]); }
	/* other ciphers: never */
	set(pw); for (uint32_t c = 0; c < 20; c++) if (c != 6 && c != 10) { WiFiJoinParams p{}; CHECK(!anxJoinKeyPSK(p, c, 32, pmk, 32, pmk) && !p.hasPMK); }
	/* nor a key that merely looks like text, of the finished kind too */
	for (uint32_t c = 0; c < 20; c++) if (c != 10) { WiFiJoinParams p{}; CHECK(!anxJoinKeyPSK(p, c, n, key, 0, none) && !p.hasPMK && !p.passphrase[0]); }
	{ WiFiJoinParams p{}; memcpy(p.passphrase, pw, n); memcpy(p.pmk, pmk, 32); anxWipe(&p, sizeof p); WiFiJoinParams z{}; CHECK(!memcmp(&p, &z, sizeof p)); }
	/* WPA3: the password alone, as short as one byte, and UTF-8; never a finished key */
	{ WiFiJoinParams p{}; set("\xc3\xa4"); CHECK(anxJoinPasswordSAE(p, 10, 2, key) && !p.hasPMK && !strcmp(p.passphrase, "\xc3\xa4")); }
	{ WiFiJoinParams p{}; memset(key, 'x', sizeof key); CHECK(anxJoinPasswordSAE(p, 10, 63, key) && strlen(p.passphrase) == 63); }
	const uint32_t wrong3[] = { 0, 64, 0xffffffffu };
	for (uint32_t l : wrong3) { WiFiJoinParams p{}; CHECK(!anxJoinPasswordSAE(p, 10, l, key) && !p.passphrase[0]); }
	key[3] = 0; { WiFiJoinParams p{}; CHECK(!anxJoinPasswordSAE(p, 10, 12, key) && !p.passphrase[0]); }
	{ WiFiJoinParams p{}; CHECK(!anxJoinPasswordSAE(p, 6, 32, pmk) && !p.hasPMK && !p.passphrase[0]); }
	if (!bad) printf("test_join_key: ok\n");
	return bad;
}
