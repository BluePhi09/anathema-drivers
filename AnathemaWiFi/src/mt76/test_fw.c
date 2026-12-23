/* SPDX-License-Identifier: ISC */
/* Host test for the MediaTek firmware reader: synthetic images, truncations, and real files when given
 * (patch.bin ram.bin [patch.bin ram.bin ...]). */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mt76_fw.h"
#include "mt76_mcu.h"
#include "mt76_air.h"
#include "mt76_clear.h"

static void put_be32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static void put_le32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

static uint8_t *load(const char *name, size_t *n)
{
	FILE *f = fopen(name, "rb");
	assert(f);
	fseek(f, 0, SEEK_END); *n = ftell(f); rewind(f);
	uint8_t *d = malloc(*n);
	assert(fread(d, 1, *n, f) == *n);
	fclose(f);
	return d;
}

static void show(const char *name, const struct mt76_fw_image *m)
{
	uint64_t total = 0;
	printf("%s: version %s, built %s, start option %u address 0x%08x\n", name, m->version, m->build, m->start_option,
	    m->start_addr);
	for (unsigned i = 0; i < m->n; i++) {
		printf("  0x%08x %7u bytes mode 0x%08x%s\n", m->c[i].addr, m->c[i].len, m->c[i].mode,
		    m->c[i].patch_start ? " (patch start)" : "");
		total += m->c[i].len;
	}
	printf("  %u chunks, %llu bytes\n", m->n, (unsigned long long)total);
}

int main(int argc, char **argv)
{
	struct mt76_fw_image m;
	static uint8_t p[sizeof(struct mt76_connac2_patch_hdr) + 2 * sizeof(struct mt76_connac2_patch_sec) + 64];
	uint8_t *s = p + sizeof(struct mt76_connac2_patch_hdr);
	size_t hs = sizeof(struct mt76_connac2_patch_hdr) + 2 * sizeof(struct mt76_connac2_patch_sec);

	/* a patch with two sections: one plain at the patch address, one AES */
	memcpy(p, "20260101000000a", 15);
	put_be32(p + 20, 0x8a108a10);
	put_be32(p + offsetof(struct mt76_connac2_patch_hdr, desc) + 12, 2);
	put_be32(s, 0x2); put_be32(s + 4, hs); put_be32(s + 12, MT7921_PATCH_ADDRESS); put_be32(s + 16, 32);
	put_be32(s + 20, PATCH_SEC_NOT_SUPPORT);
	s += sizeof(struct mt76_connac2_patch_sec);
	put_be32(s, 0x2); put_be32(s + 4, hs + 32); put_be32(s + 12, 0xe0002800); put_be32(s + 16, 32);
	put_be32(s + 20, 0x01000003);
	assert(mt76_fw_parse_patch(p, sizeof p, &m) == MT76_FW_OK);
	assert(m.n == 2 && m.c[0].patch_start && !m.c[1].patch_start && m.c[0].mode == DL_MODE_NEED_RSP);
	assert(m.c[1].mode == (DL_MODE_NEED_RSP | DL_MODE_ENCRYPT | DL_MODE_RESET_SEC_IV | MT_PREP(DL_MODE_KEY_IDX, 3)));
	assert(!strcmp(m.version, "8a108a10") && m.c[1].data == p + hs + 32);
	for (size_t cut = 0; cut < sizeof p; cut++)
		assert(mt76_fw_parse_patch(p, cut, &m) != MT76_FW_OK);
	put_be32(p + sizeof(struct mt76_connac2_patch_hdr) + 16, 0xfffffff0);   /* length that would wrap */
	assert(mt76_fw_parse_patch(p, sizeof p, &m) == MT76_FW_RANGE);

	/* a RAM image: a downloaded region, a data-only one (a country table), and an override region */
	static uint8_t r[16 + 8 + 4 + 3 * sizeof(struct mt76_connac2_fw_region) + sizeof(struct mt76_connac2_fw_trailer)];
	uint8_t *e = r + 28;
	struct mt76_connac2_fw_trailer *t = (void *)(r + sizeof r - sizeof *t);
	put_le32(e + 16, 0x915000); put_le32(e + 20, 16); e[24] = FW_FEATURE_SET_ENCRYPT | FW_FEATURE_ENCRY_MODE;
	e += sizeof(struct mt76_connac2_fw_region);
	put_le32(e + 20, 8); e[24] = FW_FEATURE_NON_DL; e[25] = 2;
	e += sizeof(struct mt76_connac2_fw_region);
	put_le32(e + 16, 0x2000000); put_le32(e + 20, 4); e[24] = FW_FEATURE_OVERRIDE_ADDR;
	t->n_region = 3; memcpy(t->fw_ver, "____010000", 10); memcpy(t->build_date, "20260101000000", 14);
	assert(mt76_fw_parse_ram(r, sizeof r, &m) == MT76_FW_OK);
	assert(m.n == 2 && m.c[0].addr == 0x915000 && m.c[1].data == r + 24 && m.start_addr == 0x2000000);
	assert(m.start_option == FW_START_OVERRIDE && m.c[0].mode == (DL_MODE_NEED_RSP | DL_MODE_ENCRYPT |
	    DL_MODE_RESET_SEC_IV | DL_CONFIG_ENCRY_MODE_SEL));
	put_le32(r + 28 + 20, 25);      /* the first region reaches into the table */
	assert(mt76_fw_parse_ram(r, sizeof r, &m) == MT76_FW_RANGE);
	puts("synthetic: ok");

	/* the world domain: no channel 14, nothing above 165, 5 GHz listens first, 5.8 GHz at 13 dBm, two chains -3 dB */
	assert(!mt76_air_chan(14) && !mt76_air_chan(169) && mt76_air_chan(165) && mt76_air_chan(1)->flags == 0);
	assert(mt76_air_chan(12)->flags & MT76_CHAN_NO_IR && mt76_air_chan(36)->flags & MT76_CHAN_NO_IR);
	assert(mt76_air_chan(52)->flags & MT76_CHAN_RADAR && !(mt76_air_chan(149)->flags & MT76_CHAN_RADAR));
	/* 5 GHz goes first while it is usable, not at any price */
	assert(mt76_air_score(36, -70) > mt76_air_score(6, -55) && mt76_air_score(36, -80) < mt76_air_score(6, -70));
	assert(mt76_air_score(36, -70) < mt76_air_score(6, -45) && mt76_air_score(36, -50) > mt76_air_score(149, -60));
	assert(mt76_air_limit(MT76_AIR_2G, 6, 2) == 34 && mt76_air_limit(MT76_AIR_2G, 6, 1) == 40);
	assert(mt76_air_limit(MT76_AIR_2G, 14, 2) == MT76_AIR_UNUSED_LIMIT && mt76_air_limit(MT76_AIR_5G, 169, 2) == 2);
	assert(mt76_air_limit(MT76_AIR_5G, 151, 2) == 20 && mt76_air_limit(MT76_AIR_5G, 144, 2) == 34);
	assert(mt76_air_limit(MT76_AIR_5G, 155, 1) == 26 && mt76_air_limit(MT76_AIR_6G, 37, 2) == 2);
	assert(mt76_air_limit(MT76_AIR_5G, 142, 2) == 34 && mt76_air_limit(MT76_AIR_5G, 138, 2) == 34 && mt76_air_limit(MT76_AIR_5G, 50, 2) == 34);
	assert(mt76_air_limit(MT76_AIR_5G, 173, 1) == 2 && mt76_air_limit(MT76_AIR_5G, 159, 1) == 26);
	{
		/* every channel of every band in commands of 8, the last flagged, nothing above the table */
		static uint8_t c[MT76_POWER_CMD_MAX];
		unsigned total = 0, lasts = 0;
		for (int b = 1; b <= 3; b++)
			for (unsigned k = 0; ; k++) {
				size_t n = mt76_air_power_cmd(c, b, k, 2, "00", b == 3);
				if (!n)
					break;
				const struct mt76_connac_tx_power_limit_tlv *h = (const void *)c;
				const struct mt76_connac_sku_tlv *s = (const void *)(h + 1);
				assert(h->band == b && h->n_chan >= 1 && h->n_chan <= 8 && n == sizeof *h + h->n_chan * sizeof *s);
				assert(!memcmp(h->alpha2, "00", 2));
				for (unsigned i = 0; i < h->n_chan; i++, total++)
					for (int r = 0; r < MT_SKU_POWER_LIMIT; r++)
						assert(s[i].pwr_limit[r] == mt76_air_limit(b, s[i].channel, 2) && s[i].pwr_limit[r] <= 34);
				lasts += h->last_msg;
			}
		assert(total == 14 + 48 + 109 && lasts == 1);
	}
	/* rates: lowest basic, or lowest listed when none is marked; hardware numbers as mt76_rates */
	{
		static const uint8_t g[] = { 1, 8, 0x82, 0x84, 0x8b, 0x96, 0x24, 0x30, 0x48, 0x6c };
		static const uint8_t ng[] = { 1, 4, 0x0c, 0x92, 0x24, 0x30 };       /* no 11b, 9 Mb/s basic */
		static const uint8_t a[] = { 1, 4, 0x8c, 0x12, 0x98, 0x24 };
		assert(mt76_air_rates(g, sizeof g, 0, 1) == 0x0f && mt76_air_lowest_rate(0x0f, 0) == 0);
		assert(mt76_air_rates(ng, sizeof ng, 0, 1) == 0x20 && mt76_air_lowest_rate(0x20, 0) == (1 << 6 | 15));
		assert(mt76_air_rates(a, sizeof a, 1, 1) == 0x05 && mt76_air_lowest_rate(0x05, 1) == (1 << 6 | 11));
		assert(mt76_air_rates(a, 0, 1, 1) == 1);
	}
	/* one path: that antenna; two: both (24), as Linux sends on these cards */
	assert(mt76_fixed_rate_spe(1) == 0 && mt76_fixed_rate_spe(2) == 1 && mt76_fixed_rate_spe(3) == 24);
	{
		static const uint8_t b[] = { 0, 2, 'a', 'b', 5, 4, 0, 3, 0, 0, 37, 3, 1, 11, 4, 48, 2, 1, 0 };
		static const uint8_t x[] = { 60, 4, 0, 81, 6, 9, 37, 2, 1, 11 };      /* the second is too short */
		static const uint8_t act[] = { 0, 4, 37, 3, 0, 36, 1 }, pub[] = { 4, 4, 1, 115, 40, 2 }, ba[] = { 3, 0, 1, 0 };
		struct mt76_air_bss_info i;
		mt76_air_bss_info(b, sizeof b, &i);
		assert(i.dtim == 3 && i.csa && i.csa_quiet && i.csa_channel == 11 && i.csa_count == 4);
		mt76_air_bss_info(x, sizeof x, &i);
		assert(!i.dtim && i.csa && !i.csa_quiet && i.csa_channel == 6 && i.csa_count == 9);
		mt76_air_bss_info(b, 12, &i);                                          /* cut inside the switch */
		assert(i.dtim == 3 && !i.csa);
		assert(mt76_air_csa_action(act, sizeof act, &i) && !i.csa_quiet && i.csa_channel == 36);
		assert(mt76_air_csa_action(pub, sizeof pub, &i) && i.csa_quiet && i.csa_channel == 40 && i.csa_count == 2);
		assert(!mt76_air_csa_action(ba, sizeof ba, &i) && !mt76_air_csa_action(act, 1, &i));
		assert(mt76_air_ies_fit(b, sizeof b, 2048) == sizeof b && mt76_air_ies_fit(b, sizeof b, 16) == 15);
		assert(mt76_air_ies_fit(b, sizeof b - 1, 2048) == 15 && mt76_air_ies_fit(b, 1, 2048) == 0);
	}
	puts("world domain, power tables, rates, antennas, beacons: ok");

	for (int i = 1; i + 1 < argc; i += 2) {
		size_t n;
		uint8_t *d = load(argv[i], &n);
		assert(mt76_fw_parse_patch(d, n, &m) == MT76_FW_OK);
		show(argv[i], &m);
		for (size_t cut = 0; cut < n; cut += 509) mt76_fw_parse_patch(d, cut, &m);
		free(d);
		d = load(argv[i + 1], &n);
		assert(mt76_fw_parse_ram(d, n, &m) == MT76_FW_OK && m.n >= 2);
		show(argv[i + 1], &m);
		assert(m.clc && m.clc_len);
		for (int encap = 0; encap < 2; encap++) {
			static uint8_t c[2048];
			size_t pos = 0;
			int k, w = 0, us = 0;
			while ((k = mt76_air_clc_cmd(c, sizeof c, m.clc, m.clc_len, "00", encap, 0, &pos)) > 0) {
				const struct mt7921_clc_req *q = (const void *)c;
				assert(q->ver == 1 && q->len == k && q->idx < MT7921_CLC_INDEXES && !memcmp(q->alpha2, "00", 2));
				assert(q->env == 1 && q->mtcl_conf == 0xff);
				w++;
			}
			assert(k == 0 && (w >= 1 || encap == 1));
			pos = 0;
			while ((k = mt76_air_clc_cmd(c, sizeof c, m.clc, m.clc_len, "US", encap, 1, &pos)) > 0)
				us++, assert(((const struct mt7921_clc_req *)c)->cap == 1 && ((const struct mt7921_clc_req *)c)->env == 0);
			pos = 0;
			assert(mt76_air_clc_cmd(c, sizeof c, m.clc, m.clc_len, "Q9", encap, 0, &pos) == 0);
			printf("  CLC (efuse type %d): %d world records, %d for US\n", encap, w, us);
		}
		for (size_t cut = 0; cut < m.clc_len; cut += 997) {
			static uint8_t c[2048];
			size_t pos = 0;
			while (mt76_air_clc_cmd(c, sizeof c, m.clc, cut, "00", 0, 0, &pos) > 0)
				;
		}
		for (size_t cut = 0; cut < n; cut += 4093) mt76_fw_parse_ram(d, cut, &m);
		free(d);
	}
	return 0;
}
