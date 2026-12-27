/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2013 Adrian Chadd <adrian@freebsd.org>
 * Copyright (c) 2019 Vladimir Kondratyev <wulf@FreeBSD.org>
 * Copyright (c) 2023 Future Crew LLC.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

/*
 * Realtek: which firmware the controller wants, and how it gets it. After FreeBSD's usr.sbin/bluetooth/rtlbtfw
 * (rtlbt_fw.c, rtlbt_hw.c, main.c) and sys/netgraph/bluetooth/drivers/ubt/ng_ubt_rtl.c. Differences on purpose:
 *  - every length and offset in a file is checked without overflow;
 *  - a piece that the chip refuses (status) ends the download at once;
 *  - controllers with a security key are refused: FreeBSD's parser finds the signed header and then leaves it out.
 */
#include "btfw.h"
#ifdef KERNEL
#include <libkern/libkern.h>
#else
#include <stdio.h>
#endif
#include <string.h>

static const struct chip {
	uint16_t lmp_subversion, hci_revision;
	uint8_t hci_version;
	bool plain;             /* the file is the patch, without a header */
	bool needs_config;
	const char *name, *suffix;
} chips[] = {
	{ 0x1200, 0x0b, 0x06, true,  false, "rtl8723a",   "_fw.bin" },
	{ 0x8723, 0x0b, 0x06, false, false, "rtl8723b",   "_fw.bin" },
	{ 0x8723, 0x0d, 0x08, false, true,  "rtl8723d",   "_fw.bin" },
	{ 0x8821, 0x0a, 0x06, false, false, "rtl8821a",   "_fw.bin" },
	{ 0x8821, 0x0c, 0x08, false, false, "rtl8821c",   "_fw.bin" },
	{ 0x8761, 0x0a, 0x06, false, false, "rtl8761a",   "_fw.bin" },
	{ 0x8761, 0x0b, 0x0a, false, false, "rtl8761bu",  "_fw.bin" },
	{ 0x8822, 0x0c, 0x0a, false, false, "rtl8822cu",  "_fw.bin" },
	{ 0x8822, 0x0b, 0x07, false, true,  "rtl8822b",   "_fw.bin" },
	{ 0x8852, 0x0a, 0x0b, false, false, "rtl8852au",  "_fw.bin" },
	{ 0x8852, 0x0b, 0x0b, false, false, "rtl8852bu",  "_fw.bin" },
	{ 0x8852, 0x0c, 0x0c, false, false, "rtl8852cu",  "_fw_v2.bin" },
	{ 0x8851, 0x0b, 0x0c, false, false, "rtl8851bu",  "_fw.bin" },
	{ 0x8922, 0x0a, 0x0c, false, false, "rtl8922au",  "_fw.bin" },
	{ 0x8852, 0x87, 0x0c, false, false, "rtl8852btu", "_fw.bin" },
};

/* the project id at the end of a file: which lmp_subversion it is for */
static uint16_t project_lmp(uint8_t id)
{
	switch (id) {
	case 0: return 0x1200;
	case 1: case 9: case 19: return 0x8723;
	case 2: case 10: return 0x8821;
	case 3: case 14: return 0x8761;
	case 7: return 0x8703;
	case 8: case 13: case 33: return 0x8822;
	case 18: case 20: case 25: case 47: return 0x8852;
	case 36: return 0x8851;
	case 44: return 0x8922;
	}
	return 0;
}

enum { V1_HEADER = 14, V2_HEADER = 20, PIECE = 252 };

enum btfw_state btfw_rtl_identify(struct btfw *b)
{
	const uint8_t *v;
	char n[BTFW_NAME_MAX];
	/* status, hci version, hci revision (2), lmp version, manufacturer (2), lmp subversion (2) */
	if (btfw_command(b, 0x1001, 0, 0, false, &v) != 9 || v[0])
		return BTFW_FAILED;
	uint16_t rev = btfw_le16(v + 2), lmp = btfw_le16(v + 7);
	uint8_t hci = v[1];
	for (unsigned i = 0; i < sizeof chips / sizeof chips[0]; i++) {
		const struct chip *c = &chips[i];
		if (c->lmp_subversion != lmp || c->hci_revision != rev || c->hci_version != hci)
			continue;
		snprintf(n, sizeof n, "%s%s", c->name, c->suffix);
		const char *r = btfw_real_name(n);
		if (!b->ops->known(b->ctx, r))
			return BTFW_RUNNING;
		snprintf(b->files[0], BTFW_NAME_MAX, "%s", r);
		b->nfiles = 1;
		b->kind = (int)i;
		b->lmp_subversion = lmp;
		if (c->plain)
			return BTFW_NEEDS;
		snprintf(n, sizeof n, "%s_config.bin", c->name);
		r = btfw_real_name(n);
		if (b->ops->known(b->ctx, r))
			snprintf(b->files[b->nfiles++], BTFW_NAME_MAX, "%s", r);
		else if (c->needs_config)
			return BTFW_RUNNING;
		return BTFW_NEEDS;
	}
	/* a firmware already running reports another lmp_subversion than the chip's ROM; so does a chip we don't know */
	btfw_say(b, "Realtek controller %04x revision %x version %x: nothing to load", lmp, rev, hci);
	return BTFW_RUNNING;
}

/* 1 or 2, the kind of file, and the lmp_subversion it is for; 0: neither */
static int file_kind(const uint8_t *fw, size_t len, uint16_t *lmp)
{
	static const uint8_t end[4] = { 0x51, 0x04, 0xfd, 0x77 };
	int kind = 0;
	size_t header = 0;
	if (len >= 8 && !memcmp(fw, "Realtech", 8)) {
		kind = 1;
		header = V1_HEADER;
	} else if (len >= 8 && !memcmp(fw, "RTBTCore", 8)) {
		kind = 2;
		header = V2_HEADER;
	}
	if (!kind || len < header + sizeof end + 3 || memcmp(fw + len - sizeof end, end, sizeof end))
		return 0;
	/* backwards: what, length, data */
	for (size_t p = len - sizeof end; p >= header + 2;) {
		uint8_t what = fw[p - 1], n = fw[p - 2];
		p -= 2;
		if (what == 0xff || p < header + n)
			return 0;
		p -= n;
		if (what == 0) {
			*lmp = n == 1 ? project_lmp(fw[p]) : 0;
			return *lmp ? kind : 0;
		}
	}
	return 0;
}

static int patch_v1(struct btfw *b, const uint8_t *fw, size_t len, size_t extra, uint8_t **out, size_t *out_len)
{
	uint32_t num = btfw_le16(fw + 12);
	if (len < V1_HEADER + 8u * (size_t)num)
		return -1;
	const uint8_t *ids = fw + V1_HEADER, *lens = ids + 2 * num, *at = lens + 2 * num;
	for (uint32_t i = 0; i < num; i++) {
		if (btfw_le16(ids + 2 * i) != b->rom_version + 1u)
			continue;
		size_t n = btfw_le16(lens + 2 * i), o = btfw_le32(at + 4 * i);
		if (n < 4 || o > len || n > len - o)
			return -1;
		uint8_t *p = b->ops->alloc(n + extra);
		if (!p)
			return -1;
		/* its last four bytes give way to the file's version */
		memcpy(p, fw + o, n - 4);
		memcpy(p + n - 4, fw + 8, 4);
		*out = p;
		*out_len = n;
		return 0;
	}
	return -1;
}

/* one run over all sections. Those for this chip with priority `prio` go to `out` (if there is one), the last one first, as
 * FreeBSD sorts them. Their length, or -1 */
static int64_t collect_v2(struct btfw *b, const uint8_t *fw, size_t len, int prio, uint8_t *out)
{
	size_t p = V2_HEADER, end = len - 7, total = 0;
	uint32_t num = btfw_le32(fw + 16);
	if (out) {
		int64_t n = collect_v2(b, fw, len, prio, 0);
		if (n <= 0)
			return n;
		out += n;               /* filled from its end */
	}
	for (uint32_t i = 0; i < num && p + 8 <= end; i++) {
		uint32_t what = btfw_le32(fw + p), n = btfw_le32(fw + p + 4);
		p += 8;
		if (n > end - p)
			break;
		size_t s = p, send = p + n;
		p = send;
		if (what != 1 && what != 2)     /* 3: signed headers, for chips with a key */
			continue;
		if (n < 4)
			return -1;
		uint32_t subs = btfw_le16(fw + s);
		s += 4;
		for (uint32_t k = 0; k < subs && s + 8 <= send; k++) {
			uint8_t eco = fw[s], pr = fw[s + 1];
			uint32_t sl = btfw_le32(fw + s + 4);
			s += 8;
			if (sl > send - s)
				break;
			if (eco == b->rom_version + 1u && (prio < 0 || pr == prio)) {
				total += sl;
				if (out) {
					out -= sl;
					memcpy(out, fw + s, sl);
				}
			}
			s += sl;
		}
	}
	return (int64_t)total;
}

static int patch_v2(struct btfw *b, const uint8_t *fw, size_t len, size_t extra, uint8_t **out, size_t *out_len)
{
	int64_t n = collect_v2(b, fw, len, -1, 0);
	if (n <= 0)
		return -1;
	uint8_t *p = b->ops->alloc((size_t)n + extra);
	if (!p)
		return -1;
	size_t o = 0;
	for (int prio = 0; prio < 256; prio++)
		o += (size_t)collect_v2(b, fw, len, prio, p + o);
	*out = p;
	*out_len = o;
	return 0;
}

int btfw_rtl_patch(struct btfw *b, const uint8_t *fw, size_t len, size_t extra, uint8_t **out, size_t *out_len)
{
	uint16_t lmp = 0;
	int kind = file_kind(fw, len, &lmp);
	if (!kind || lmp != b->lmp_subversion)
		return -1;
	return kind == 1 ? patch_v1(b, fw, len, extra, out, out_len) : patch_v2(b, fw, len, extra, out, out_len);
}

/* the last piece carries a mark, and may be empty */
static int send(struct btfw *b, const uint8_t *p, size_t len)
{
	uint8_t d[1 + PIECE], index = 0;
	for (size_t i = 0;; i += PIECE) {
		bool last = len - i < PIECE;
		uint32_t n = last ? (uint32_t)(len - i) : PIECE;
		const uint8_t *r;
		d[0] = index | (last ? 0x80 : 0);
		memcpy(d + 1, p + i, n);
		int e = btfw_command(b, 0xfc20, d, (uint8_t)(1 + n), false, &r);
		if (e != 2 || r[0]) {
			btfw_say(b, "piece %u of %s not taken (%d, status %02x)", (unsigned)(i / PIECE), b->files[0], e, e > 0 ? r[0] : 0);
			return -1;
		}
		if (last)
			return 0;
		index = index == 0x7f ? 1 : index + 1;
	}
}

int btfw_rtl_load(struct btfw *b)
{
	const uint8_t *fw, *cfg = 0, *v;
	size_t len, cfg_len = 0, n = 0;
	uint8_t *patch = 0;
	uint16_t lmp;
	if (!b->ops->file(b->ctx, b->files[0], &fw, &len) || !len)
		return -1;
	if (chips[b->kind].plain && !file_kind(fw, len, &lmp))
		return send(b, fw, len);
	if (b->nfiles > 1 && !b->ops->file(b->ctx, b->files[1], &cfg, &cfg_len))
		return -1;
	if (btfw_command(b, 0xfc6d, 0, 0, false, &v) != 2 || v[0])
		return -1;
	b->rom_version = v[1];
	if (file_kind(fw, len, &lmp) == 2) {
		static const uint8_t key[5] = { 0x10, 0xa4, 0x0d, 0x00, 0xb0 };
		if (btfw_command(b, 0xfc61, key, sizeof key, false, &v) != 3 || v[0])
			return -1;
		if (v[1]) {
			btfw_say(b, "this Realtek controller wants firmware signed for key %u: not supported yet", v[1]);
			return -1;
		}
	}
	if (btfw_rtl_patch(b, fw, len, cfg_len, &patch, &n) < 0) {
		btfw_say(b, "%s has nothing for this controller (ROM version %u)", b->files[0], b->rom_version);
		return -1;
	}
	size_t room = n + cfg_len;
	if (cfg_len)
		memcpy(patch + n, cfg, cfg_len);
	int e = send(b, patch, room);
	b->ops->release(patch, room);
	if (e)
		return e;
	if (btfw_command(b, 0x1001, 0, 0, false, &v) == 9 && !v[0])
		btfw_say(b, "firmware version %04x %04x", btfw_le16(v + 2), btfw_le16(v + 7));
	else
		return -1;
	return 0;
}
