/* SPDX-License-Identifier: ISC */
/*
 * What the MediaTek backend may put on the air. See mt76_air.h.
 *
 * Command layouts, the channel lists of the power command, the CLC record walk and the rate numbers follow Linux
 * v6.18.67 drivers/net/wireless/mediatek/mt76: mt76_connac_mcu.c (mt76_connac_mcu_rate_txpower_band), mt7921/mcu.c
 * (mt7921_load_clc, __mt7921_mcu_set_clc), mt76_connac_mac.c (mt76_connac2_mac_tx_rate_val), Copyright (C) 2020
 * MediaTek Inc., and mac80211.c of the same directory (mt76_rates), Copyright (C) 2016 Felix Fietkau <nbd@nbd.name>;
 * each SPDX ISC there.
 *
 * The limits themselves are NOT from Linux: there they come from cfg80211 and its database. The table below is this
 * project's own "world" domain, the lowest of the public rules it knows (each entry says which).
 *
 * Permission to use, copy, modify, and/or distribute this software for any purpose with or without fee is hereby
 * granted, provided that the above copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES WITH REGARD TO THIS SOFTWARE INCLUDING
 * ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY SPECIAL,
 * DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS,
 * WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE
 * USE OR PERFORMANCE OF THIS SOFTWARE.
 */
#include <string.h>
#include "mt76_air.h"

#define P MT76_CHAN_NO_IR
#define R (MT76_CHAN_NO_IR | MT76_CHAN_RADAR)
/*
 * 2.4 GHz: 100 mW (ETSI EN 300 328). 12 and 13 are not allowed everywhere: listen first. 14 (Japan, 802.11b): never.
 * 5150-5350 and 5470-5725 MHz: 100 mW, what EN 301 893 leaves a device without transmit power control on 5250-5350;
 * 52-144 are shared with radar. 5725-5850: 25 mW, the European short-range limit (EN 300 440); 13 dBm is under it.
 * All of 5 GHz: listen first, some country forbids each part of it.
 */
const struct mt76_air_chan mt76_air_chans[] = {
	{ 1, 0, 20 }, { 2, 0, 20 }, { 3, 0, 20 }, { 4, 0, 20 }, { 5, 0, 20 }, { 6, 0, 20 }, { 7, 0, 20 }, { 8, 0, 20 },
	{ 9, 0, 20 }, { 10, 0, 20 }, { 11, 0, 20 }, { 12, P, 20 }, { 13, P, 20 },
	{ 36, P, 20 }, { 40, P, 20 }, { 44, P, 20 }, { 48, P, 20 }, { 52, R, 20 }, { 56, R, 20 }, { 60, R, 20 }, { 64, R, 20 },
	{ 100, R, 20 }, { 104, R, 20 }, { 108, R, 20 }, { 112, R, 20 }, { 116, R, 20 }, { 120, R, 20 }, { 124, R, 20 },
	{ 128, R, 20 }, { 132, R, 20 }, { 136, R, 20 }, { 140, R, 20 }, { 144, R, 20 },
	{ 149, P, 13 }, { 153, P, 13 }, { 157, P, 13 }, { 161, P, 13 }, { 165, P, 13 },
};
#undef P
#undef R
const unsigned mt76_air_chan_count = sizeof mt76_air_chans / sizeof mt76_air_chans[0];

const struct mt76_air_chan *mt76_air_chan(uint8_t ch)
{
	for (unsigned i = 0; i < mt76_air_chan_count; i++)
		if (mt76_air_chans[i].ch == ch)
			return &mt76_air_chans[i];
	return 0;
}

int8_t mt76_air_limit(int band, uint8_t ch, unsigned chains)
{
	int dbm = 0;

	if (band == MT76_AIR_2G && ch >= 1 && ch <= 13) {
		dbm = mt76_air_chan(ch)->dbm;
	} else if (band == MT76_AIR_5G && ch <= 165) {
		/* a 20 MHz channel has its own limit; a wider channel's centre (38, 42, 50, ...) the lowest of the 20 MHz
		 * channels within 6 numbers (40 and 80 MHz; at 160 MHz the neighbours further out have the same limit) */
		const struct mt76_air_chan *own = mt76_air_chan(ch);
		for (unsigned i = 0; !own && i < mt76_air_chan_count; i++) {
			const struct mt76_air_chan *c = &mt76_air_chans[i];
			if (c->ch > 14 && ch + 6 >= c->ch && ch <= c->ch + 6 && (!dbm || c->dbm < dbm))
				dbm = c->dbm;
		}
		if (own)
			dbm = own->dbm;
	}
	if (!dbm)
		return MT76_AIR_UNUSED_LIMIT;
	/* the rules are for all antennas together; the command does not say whether it means one. Assume it does */
	return (int8_t)(2 * dbm - (chains > 1 ? 6 : 0));
}

static const uint8_t list2[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14 };
static const uint8_t list5[] = {
	36, 38, 40, 42, 44, 46, 48, 50, 52, 54, 56, 58, 60, 62, 64, 100, 102, 104, 106, 108, 110, 112, 114, 116, 118, 120, 122,
	124, 126, 128, 132, 134, 136, 138, 140, 142, 144, 149, 151, 153, 155, 157, 159, 161, 165, 169, 173, 177
};
static const uint8_t list6[] = {
	1, 3, 5, 7, 9, 11, 13, 15, 17, 19, 21, 23, 25, 27, 29, 33, 35, 37, 39, 41, 43, 45, 47, 49, 51, 53, 55, 57, 59, 61, 65,
	67, 69, 71, 73, 75, 77, 79, 81, 83, 85, 87, 89, 91, 93, 97, 99, 101, 103, 105, 107, 109, 111, 113, 115, 117, 119, 121,
	123, 125, 129, 131, 133, 135, 137, 139, 141, 143, 145, 147, 149, 151, 153, 155, 157, 161, 163, 165, 167, 169, 171,
	173, 175, 177, 179, 181, 183, 185, 187, 189, 193, 195, 197, 199, 201, 203, 205, 207, 209, 211, 213, 215, 217, 219,
	221, 225, 227, 229, 233
};

size_t mt76_air_power_cmd(uint8_t *out, int band, unsigned n, unsigned chains, const char alpha2[2], int last)
{
	const uint8_t *list = band == MT76_AIR_2G ? list2 : band == MT76_AIR_5G ? list5 : list6;
	unsigned count = band == MT76_AIR_2G ? sizeof list2 : band == MT76_AIR_5G ? sizeof list5 : sizeof list6;
	struct mt76_connac_tx_power_limit_tlv *h = (struct mt76_connac_tx_power_limit_tlv *)out;
	struct mt76_connac_sku_tlv *s = (struct mt76_connac_sku_tlv *)(h + 1);
	unsigned i, k = 0;

	if (n * 8 >= count)
		return 0;
	memset(h, 0, sizeof *h);
	for (i = n * 8; i < count && k < 8; i++, k++) {
		s[k].channel = list[i];
		/* one limit for every rate (Linux differs only with a board's own table), in the unused places too */
		memset(s[k].pwr_limit, mt76_air_limit(band, list[i], chains), sizeof s[k].pwr_limit);
	}
	h->n_chan = (uint8_t)k;
	h->band = (uint8_t)band;
	h->last_msg = last && i == count;
	memcpy(h->alpha2, alpha2, 2);
	return sizeof *h + k * sizeof *s;
}

static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

/* CLC records (len, index, version, countries, type, 8 reserved), each with rules (country, type, len, data) */
int mt76_air_clc_cmd(uint8_t *out, size_t size, const uint8_t *clc, size_t len, const char alpha2[2], int encap,
    int event, size_t *pos)
{
	size_t rec = 0;
	uint32_t taken = 0;                     /* only the first usable record of an index counts (mt7921_load_clc) */

	while (rec < len) {
		uint32_t rl;
		uint8_t idx;

		if (len - rec < 16)
			return -1;
		rl = rd32(clc + rec);
		idx = clc[rec + 4];
		if (rl < 16 || rl > len - rec)
			return -1;
		if (idx < MT7921_CLC_INDEXES && !(taken & 1u << idx) &&
		    (idx != MT7921_CLC_POWER || (clc[rec + 7] & 1) == (encap & 1))) {
			size_t o = rec + 16, end = rec + rl;
			taken |= 1u << idx;
			while (end - o > 16) {
				uint32_t dl = clc[o + 4] | clc[o + 5] << 8;
				const uint8_t *r = clc + o;
				if (dl + 6 > end - o)
					break;
				o += 6 + dl;
				if (o <= *pos || r[0] != (uint8_t)alpha2[0] || r[1] != (uint8_t)alpha2[1])
					continue;
				struct mt7921_clc_req *q = (struct mt7921_clc_req *)out;
				if (sizeof *q + dl > size)
					return -1;
				memset(q, 0, sizeof *q);
				q->ver = 1;
				q->len = (uint16_t)(sizeof *q + dl);
				q->idx = idx;
				/* "indoor" for the world record, as Linux; any environment for a country */
				q->env = alpha2[0] == '0' && alpha2[1] == '0';
				q->cap = event ? 1 : 0;
				memcpy(q->alpha2, r, 2);
				memcpy(q->type, r + 2, 2);
				q->mtcl_conf = 0xff;            /* no BIOS table */
				memcpy(out + sizeof *q, r + 6, dl);
				*pos = o;
				return (int)(sizeof *q + dl);
			}
		}
		rec += rl;
	}
	return 0;
}

static const uint8_t ofdm_units[8] = { 12, 18, 24, 36, 48, 72, 96, 108 };   /* 500 kbit/s */
static const uint8_t cck_units[4] = { 2, 4, 11, 22 };

uint16_t mt76_air_rates(const uint8_t *ies, size_t len, int g5, int basic_only)
{
	uint16_t v = 0, all = 0;

	for (size_t i = 0; i + 2 <= len && i + 2 + ies[i + 1] <= len; i += 2 + ies[i + 1]) {
		if (ies[i] != 1 && ies[i] != 50)
			continue;
		for (unsigned j = 0; j < ies[i + 1]; j++) {
			uint8_t r = ies[i + 2 + j];
			uint16_t b = 0;
			for (int k = 0; k < 8; k++)
				if ((r & 0x7f) == ofdm_units[k])
					b = (uint16_t)(1u << (g5 ? k : k + 4));
			for (int k = 0; k < 4 && !g5; k++)
				if ((r & 0x7f) == cck_units[k])
					b = (uint16_t)(1u << k);
			all |= b;
			if (r & 0x80)
				v |= b;
		}
	}
	if (!basic_only || !v)
		v = all;                        /* none marked basic: any it lists */
	return v ? v : 1;
}

uint16_t mt76_air_lowest_rate(uint16_t rates, int g5)
{
	static const uint8_t ofdm_hw[8] = { 11, 15, 10, 14, 9, 13, 8, 12 };     /* mt76_rates */
	int i = rates ? __builtin_ctz(rates) : 0;

	if (!g5 && i < 4)
		return (uint16_t)(MT_PREP(MT_TX_RATE_MODE, MT_PHY_TYPE_CCK) | i);
	return (uint16_t)(MT_PREP(MT_TX_RATE_MODE, MT_PHY_TYPE_OFDM) | ofdm_hw[(g5 ? i : i - 4) & 7]);
}

/* ---- what beacons say (IEEE 802.11 9.4.2; what to do about a channel switch follows OpenBSD's net80211: leave such a
 * network, and join it again where it went) */

void mt76_air_bss_info(const uint8_t *ies, size_t len, struct mt76_air_bss_info *out)
{
	out->dtim = out->csa = out->csa_quiet = out->csa_channel = out->csa_count = 0;
	for (size_t i = 0; i + 2 <= len && i + 2 + ies[i + 1] <= len; i += 2 + ies[i + 1]) {
		const uint8_t *e = ies + i + 2;
		uint8_t n = ies[i + 1];

		if (ies[i] == 5 && n >= 4) {                    /* TIM: count, period, ... */
			out->dtim = e[1];
		} else if (ies[i] == 37 && n >= 3) {            /* channel switch: mode, channel, count */
			out->csa = 1;
			out->csa_quiet = e[0] == 1;
			out->csa_channel = e[1];
			out->csa_count = e[2];
		} else if (ies[i] == 60 && n >= 4) {            /* extended: mode, operating class, channel, count */
			out->csa = 1;
			out->csa_quiet |= e[0] == 1;
			out->csa_channel = e[2];
			out->csa_count = e[3];
		}
	}
}

int mt76_air_csa_action(const uint8_t *body, size_t len, struct mt76_air_bss_info *out)
{
	out->dtim = out->csa = out->csa_quiet = out->csa_channel = out->csa_count = 0;
	if (len < 2 || body[1] != 4)
		return 0;
	if (body[0] == 0) {                                     /* spectrum management: the element follows */
		mt76_air_bss_info(body + 2, len - 2, out);
	} else if (body[0] == 4 && len >= 6) {                  /* public: the extended one's fields */
		out->csa = 1;
		out->csa_quiet = body[2] == 1;
		out->csa_channel = body[4];
		out->csa_count = body[5];
	}
	return out->csa;
}

size_t mt76_air_ies_fit(const uint8_t *ies, size_t len, size_t max)
{
	size_t i = 0;

	while (i + 2 <= len && i + 2 + ies[i + 1] <= len && i + 2 + ies[i + 1] <= max)
		i += 2 + ies[i + 1];
	return i;
}
