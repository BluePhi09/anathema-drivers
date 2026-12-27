// The key of a join request for a network with a password (request 442). Plain functions, tested by test/test_join_key.cpp.
// macOS sends the finished 32-byte key (cipher 6). To a card that says it can do SAE it sends the password itself (cipher 10),
// for plain WPA2 networks as well, and the finished key behind it: then the password isn't even copied.
#pragma once
#include "wifi_backend.h"
using namespace anxwifi;

enum : uint32_t { kAnxCipherPMK = 6, kAnxCipherPassword = 10 };

/* KEY has room for at least kWiFiMaxPassphrase bytes, PMK for 32. False: nothing usable, P holds no key */
static inline bool anxJoinKeyPSK(WiFiJoinParams &p, uint32_t cipher, uint32_t len, const uint8_t *key, uint32_t pmkLen, const uint8_t *pmk)
{
	const uint8_t *k = nullptr;
	if (cipher == kAnxCipherPMK && len == kWiFiPMKLen)
		k = key;
	else if (cipher == kAnxCipherPassword && pmkLen == kWiFiPMKLen)
		k = pmk;
	uint8_t any = 0;
	for (uint32_t i = 0; k && i < kWiFiPMKLen; i++)
		any |= k[i];
	if (any) {
		memcpy(p.pmk, k, kWiFiPMKLen);
		p.hasPMK = 1;
		return true;
	}
	if (cipher != kAnxCipherPassword || len < 8 || len > kWiFiMaxPassphrase)
		return false;
	for (uint32_t i = 0; i < len; i++)
		if (key[i] < 32 || key[i] > 126)    /* 802.11 allows printable ASCII only; a 0 would cut it short */
			return false;
	memcpy(p.passphrase, key, len);
	p.passphrase[len] = 0;
	return true;
}

/* the password of a WPA3 network (SAE has no finished key): 1 to 63 bytes, any of them but 0. UTF-8 stays as macOS wrote it */
static inline bool anxJoinPasswordSAE(WiFiJoinParams &p, uint32_t cipher, uint32_t len, const uint8_t *key)
{
	if (cipher != kAnxCipherPassword || !len || len > kWiFiMaxPassphrase)
		return false;
	for (uint32_t i = 0; i < len; i++)
		if (!key[i])
			return false;
	memcpy(p.passphrase, key, len);
	p.passphrase[len] = 0;
	return true;
}
