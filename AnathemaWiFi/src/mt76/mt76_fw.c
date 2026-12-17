/* SPDX-License-Identifier: ISC */
/*
 * MediaTek connac2 firmware files, turned into download requests.
 *
 * Follows Linux v6.18.67 drivers/net/wireless/mediatek/mt76/mt76_connac_mcu.c (mt76_connac2_load_patch,
 * mt76_connac2_get_data_mode, mt76_connac_mcu_send_ram_firmware) and mt76_connac_mcu.h (mt76_connac_mcu_gen_dl_mode),
 * Copyright (C) 2020 MediaTek Inc., SPDX ISC there; rewritten as a parser with bounds checks.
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
#include "mt76_fw.h"
#include "mt76_mcu.h"

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

static void copy_text(char *out, size_t size, const char *in, size_t n)
{
	size_t i, o = 0;

	for (i = 0; i < n && o + 1 < size; i++)
		if (in[i] > ' ' && in[i] <= '~')
			out[o++] = in[i];
	out[o] = 0;
}

static int add(struct mt76_fw_image *img, uint32_t addr, uint32_t len, uint32_t mode, const uint8_t *data,
    size_t off, size_t file, int patch)
{
	if (off > file || len > file - off)
		return MT76_FW_RANGE;
	if (img->n == MT76_FW_MAX_CHUNKS)
		return MT76_FW_CHUNKS;
	struct mt76_fw_chunk *c = &img->c[img->n++];
	c->addr = addr;
	c->len = len;
	c->mode = mode;
	c->patch_start = patch && addr == MT7921_PATCH_ADDRESS;
	c->data = data + off;
	return MT76_FW_OK;
}

/* the ROM patch: a big-endian header, then one descriptor per section */
int mt76_fw_parse_patch(const uint8_t *d, size_t len, struct mt76_fw_image *img)
{
	const struct mt76_connac2_patch_hdr *h = (const struct mt76_connac2_patch_hdr *)d;
	uint32_t i, n;

	memset(img, 0, sizeof *img);
	if (!d || len < sizeof *h)
		return MT76_FW_SHORT;
	n = be32((const uint8_t *)&h->desc.n_region);
	if (n == 0 || n > MT76_FW_MAX_CHUNKS || len < sizeof *h + (size_t)n * sizeof(struct mt76_connac2_patch_sec))
		return MT76_FW_FORMAT;
	copy_text(img->build, sizeof img->build, h->build_date, sizeof h->build_date);
	{
		static const char hex[] = "0123456789abcdef";
		uint32_t v = be32((const uint8_t *)&h->hw_sw_ver);
		for (i = 0; i < 8; i++)
			img->version[i] = hex[(v >> (28 - 4 * i)) & 0xf];
	}
	for (i = 0; i < n; i++) {
		const uint8_t *s = d + sizeof *h + i * sizeof(struct mt76_connac2_patch_sec);
		uint32_t type = be32(s), off = be32(s + 4), addr = be32(s + 12), slen = be32(s + 16), key = be32(s + 20);
		uint32_t mode = DL_MODE_NEED_RSP;
		int r;

		if ((type & PATCH_SEC_TYPE_MASK) != PATCH_SEC_TYPE_INFO)
			return MT76_FW_FORMAT;
		if (key != PATCH_SEC_NOT_SUPPORT) {
			switch (MT_GET(PATCH_SEC_ENC_TYPE_MASK, key)) {
			case PATCH_SEC_ENC_TYPE_PLAIN:
				break;
			case PATCH_SEC_ENC_TYPE_AES:
				mode |= DL_MODE_ENCRYPT | DL_MODE_RESET_SEC_IV;
				mode |= MT_PREP(DL_MODE_KEY_IDX, key & PATCH_SEC_ENC_AES_KEY_MASK);
				break;
			case PATCH_SEC_ENC_TYPE_SCRAMBLE:
				mode |= DL_MODE_ENCRYPT | DL_CONFIG_ENCRY_MODE_SEL | DL_MODE_RESET_SEC_IV;
				break;
			default:
				return MT76_FW_FORMAT;
			}
		}
		if ((r = add(img, addr, slen, mode, d, off, len, 1)))
			return r;
	}
	return MT76_FW_OK;
}

/* the RAM code: regions from the start of the file, described by a table just before the trailer at its end */
int mt76_fw_parse_ram(const uint8_t *d, size_t len, struct mt76_fw_image *img)
{
	const struct mt76_connac2_fw_trailer *t;
	size_t table, off = 0;
	uint32_t i;

	memset(img, 0, sizeof *img);
	if (!d || len < sizeof *t)
		return MT76_FW_SHORT;
	t = (const struct mt76_connac2_fw_trailer *)(d + len - sizeof *t);
	if (t->n_region == 0 || (size_t)t->n_region * sizeof(struct mt76_connac2_fw_region) > len - sizeof *t)
		return MT76_FW_FORMAT;
	table = len - sizeof *t - (size_t)t->n_region * sizeof(struct mt76_connac2_fw_region);
	copy_text(img->version, sizeof img->version, t->fw_ver, sizeof t->fw_ver);
	copy_text(img->build, sizeof img->build, t->build_date, sizeof t->build_date);
	for (i = 0; i < t->n_region; i++) {
		const uint8_t *r = d + table + i * sizeof(struct mt76_connac2_fw_region);
		uint32_t addr = le32(r + 16), rlen = le32(r + 20), mode = DL_MODE_NEED_RSP;
		uint8_t feature = r[24];
		int e;

		if (off > table || rlen > table - off)
			return MT76_FW_RANGE;
		if (!(feature & FW_FEATURE_NON_DL)) {
			if (feature & FW_FEATURE_SET_ENCRYPT)
				mode |= DL_MODE_ENCRYPT | DL_MODE_RESET_SEC_IV;
			if (feature & FW_FEATURE_ENCRY_MODE)
				mode |= DL_CONFIG_ENCRY_MODE_SEL;
			mode |= MT_PREP(DL_MODE_KEY_IDX, MT_GET(FW_FEATURE_SET_KEY_IDX, feature));
			if (feature & FW_FEATURE_OVERRIDE_ADDR) {
				img->start_addr = addr;
				img->start_option |= FW_START_OVERRIDE;
			}
			if ((e = add(img, addr, rlen, mode, d, off, table, 0)))
				return e;
		} else if (r[25] == FW_TYPE_CLC && !img->clc) {
			img->clc = d + off;
			img->clc_len = rlen;
		}
		off += rlen;
	}
	return img->n ? MT76_FW_OK : MT76_FW_FORMAT;
}
