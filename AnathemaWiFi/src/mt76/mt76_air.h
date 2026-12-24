/* SPDX-License-Identifier: ISC */
/*
 * What the MediaTek backend may put on the air: channels, transmit-power limits, the country records (CLC) in the
 * firmware file, and the rate of management frames. Plain C, no allocation: the kext and the host test build the same
 * file. Origin and licence: mt76_air.c.
 */
#ifndef ANX_MT76_AIR_H
#define ANX_MT76_AIR_H
#include <stddef.h>
#include <stdint.h>
#include "mt76_mcu.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { MT76_AIR_2G = 1, MT76_AIR_5G = 2, MT76_AIR_6G = 3 };         /* as the firmware's commands number the bands */
enum { MT76_CHAN_NO_IR = 1 << 1, MT76_CHAN_RADAR = 1 << 3 };        /* SET_CHAN_DOMAIN flags */

struct mt76_air_chan {
	uint8_t ch;
	uint8_t flags;
	uint8_t dbm;               /* the most the world domain here allows, EIRP */
};
/* the channels this driver uses (20 MHz, 2.4 and 5 GHz); the entry for CH, or NULL when it may not be used */
extern const struct mt76_air_chan mt76_air_chans[];
extern const unsigned mt76_air_chan_count;
const struct mt76_air_chan *mt76_air_chan(uint8_t ch);

/* the limit for CH of BAND in half dBm per transmit chain: the world domain's, or MT76_AIR_UNUSED_LIMIT for a channel
 * this driver never uses */
#define MT76_AIR_UNUSED_LIMIT 2
int8_t mt76_air_limit(int band, uint8_t ch, unsigned chains);

/* SET_RATE_TX_POWER command number N (0..) for BAND into OUT (room for MT76_POWER_CMD_MAX); its length, 0 after the
 * last one. LAST: this band is the last to be sent */
#define MT76_POWER_CMD_MAX (sizeof(struct mt76_connac_tx_power_limit_tlv) + 8 * sizeof(struct mt76_connac_sku_tlv))
size_t mt76_air_power_cmd(uint8_t *out, int band, unsigned n, unsigned chains, const char alpha2[2], int last);

/* the SET_CLC commands for a country: *POS starts at 0; the length of the next one in OUT (SIZE bytes), 0 when there
 * are no more, < 0 for a damaged table. ENCAP: the card's hardware type bit from its efuse */
int mt76_air_clc_cmd(uint8_t *out, size_t size, const uint8_t *clc, size_t len, const char alpha2[2], int encap,
    int event, size_t *pos);

/* rates in an access point's elements: mac80211-style bits (2.4 GHz 0-3 CCK, 4-11 OFDM; 5 GHz 0-7 OFDM) */
uint16_t mt76_air_rates(const uint8_t *ies, size_t len, int g5, int basic_only);
/* the TXD rate field for the lowest of those rates */
uint16_t mt76_air_lowest_rate(uint16_t rates, int g5);

/* what an access point's elements say about its network now */
struct mt76_air_bss_info {
	uint8_t dtim;              /* beacons per DTIM; 0: no TIM (a probe response has none) */
	uint8_t csa;               /* it is about to change its channel ... */
	uint8_t csa_quiet;         /* ... and nobody may send on this one any more */
	uint8_t csa_channel, csa_count;
};
void mt76_air_bss_info(const uint8_t *ies, size_t len, struct mt76_air_bss_info *out);
/* the same from the body of an action frame: 1 when it announces a channel switch */
int mt76_air_csa_action(const uint8_t *body, size_t len, struct mt76_air_bss_info *out);
/* as many of the bytes as whole elements fill, at most MAX: never a cut one, which would read as another */
size_t mt76_air_ies_fit(const uint8_t *ies, size_t len, size_t max);

/* how much an access point is worth joining: its signal, and 20 dB more on 5 GHz while that is good enough to use */
static inline int mt76_air_score(uint8_t channel, int8_t rssi)
{
	return rssi + (channel > 14 && rssi >= -75 ? 20 : 0);
}

#ifdef __cplusplus
}
#endif
#endif
