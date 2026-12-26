/* SPDX-License-Identifier: ISC */
/*
 * Copyright (C) 2021 MediaTek Inc.
 *
 * Permission to use, copy, modify, and/or distribute this software for any purpose with or without fee is hereby granted,
 * provided that the above copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES WITH REGARD TO THIS SOFTWARE INCLUDING ALL
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT,
 * INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE OF
 * THIS SOFTWARE.
 */
/*
 * MediaTek MT7921 (calls itself 7961), MT7922, MT7925. Ported from drivers/bluetooth/btmtk.c and btmtk.h of Linux 7.4,
 * the two files of that folder that carry the ISC line.
 * Commands go out as every Bluetooth command does, all under one opcode; the answer is not on the interrupt endpoint but
 * has to be fetched by a control transfer, which gives nothing until the answer is there. The chip says of each part of
 * the file whether it has it already: a warm restart sends nothing twice. No USB reset afterwards.
 */
#include "btfw.h"
#ifdef KERNEL
#include <libkern/libkern.h>
#else
#include <stdio.h>
#endif
#include <string.h>

enum {
	OP_PATCH = 1, OP_FUNC = 6,
	HEADER = 32, GLOBAL = 64, MAP = 64, MAP_SPEC = 12, SPEC = 52, PIECE = 250,
	ANSWER = 64, SECTIONS_MAX = 64,
	HAVE_NOT = 0, HAVE_BUSY = 1, HAVE = 2,          /* the flag in the answer to OP_PATCH */
	REG_ID_OLD = 0x80000008, REG_ID = 0x70010200, REG_VERSION = 0x80021004, REG_FLAVOR = 0x70010020,
	REG_EP_RST = 0x74011890, REG_RST = 0x70002610, REG_RST_V3 = 0x70028610, REG_MISC = 0x70002510,
	REG_WDT = 0x740003a0, REG_INT = 0x74000024, REG_INT1 = 0x74000308,
};

static int reg(struct btfw *b, uint8_t type, uint8_t request, uint32_t addr, uint32_t *v)
{
	uint8_t d[4] = { (uint8_t)*v, (uint8_t)(*v >> 8), (uint8_t)(*v >> 16), (uint8_t)(*v >> 24) };
	int n = b->ops->setup(b->ctx, type, request, (uint16_t)(addr >> 16), (uint16_t)addr, d, 4, BTFW_CMD_MS);
	if (n != 4)
		return n < 0 ? n : -1;
	*v = btfw_le32(d);
	return 0;
}
static int get(struct btfw *b, uint32_t addr, uint32_t *v) { *v = 0; return reg(b, 0xc0, 0x63, addr, v); }
/* the second way to the registers, open also when the Bluetooth half stands still */
static int uget(struct btfw *b, uint32_t addr, uint32_t *v) { *v = 0; return reg(b, 0xde, 0x01, addr, v); }
static int uput(struct btfw *b, uint32_t addr, uint32_t v) { return reg(b, 0x5e, 0x02, addr, &v); }

/* one command and its answer. The flag of the answer, or < 0 */
static int wmt(struct btfw *b, uint8_t op, uint8_t flag, const uint8_t *data, uint8_t len)
{
	uint8_t cmd[3 + 5 + PIECE] = { 0x6f, 0xfc, (uint8_t)(5 + len), 1, op, (uint8_t)(len + 1), (uint8_t)((len + 1) >> 8), flag };
	uint8_t a[ANSWER];
	if (len > PIECE)
		return -1;
	memcpy(cmd + 8, data, len);
	int n = b->ops->control(b->ctx, cmd, 8u + len, BTFW_CMD_MS);
	if (n < 0)
		return n;
	uint64_t end = b->ops->now_ms(b->ctx) + BTFW_CMD_MS;
	for (;;) {
		n = b->ops->setup(b->ctx, 0xc0, 0x01, 48, 0, a, sizeof a, BTFW_CMD_MS);
		if (n < 0)
			return n;
		if (n) {
			if (n >= 7 && n <= (int)sizeof a && a[0] == 0xe4 && a[1] == n - 2 && a[3] == op)
				/* switching on may be answered with the flag alone or with a state of 16 bits behind it: 0404 is "on" */
				return op == OP_FUNC && n >= 9 ? a[7] != 4 || a[8] != 4 : a[6];
			btfw_say(b, "command %u: an answer of %d bytes that fits nothing (%02x %02x)", op, n, a[0], n > 3 ? a[3] : 0);
			return -1;
		}
		if (b->ops->now_ms(b->ctx) >= end) {
			btfw_say(b, "command %u: no answer", op);
			return BTFW_TIMEOUT;
		}
		b->ops->sleep(b->ctx, 1);
	}
}

enum btfw_state btfw_mtk_identify(struct btfw *b)
{
	uint32_t old, id, version, flavor;
	if (get(b, REG_ID_OLD, &old) || get(b, REG_ID, &id) || get(b, REG_VERSION, &version) || get(b, REG_FLAVOR, &flavor))
		return BTFW_FAILED;
	b->chip = id;
	const char *file = 0;
	if (old != 0x7663 && (version & 0xff) <= 1) {
		bool first = !(version & 0xff);
		if (id == 0x7961 && !first)     /* bit 7: the smaller MT7920, with a file of its own */
			file = flavor & 0x80 ? "BT_RAM_CODE_MT7961_1a_2_hdr.bin" : "BT_RAM_CODE_MT7961_1_2_hdr.bin";
		else if (id == 0x7922 && first)
			file = "BT_RAM_CODE_MT7922_1_1_hdr.bin";
		else if (id == 0x7925 && first)
			file = "BT_RAM_CODE_MT7925_1_1_hdr.bin";
	}
	if (!file || !b->ops->known(b->ctx, file)) {
		btfw_say(b, "MediaTek chip %08x, version %08x: no firmware known for it", old == 0x7663 ? old : id, version);
		return BTFW_REFUSED;
	}
	snprintf(b->files[0], sizeof b->files[0], "%s", file);
	b->nfiles = 1;
	return BTFW_NEEDS;
}

/* every offset and size before a byte is sent. The number of parts, or -1 */
int btfw_mtk_check(struct btfw *b, const uint8_t *fw, size_t len)
{
	uint32_t n = len >= HEADER + GLOBAL ? btfw_le32(fw + HEADER + 12) : 0;
	uint32_t sent = 0;
	if (!n || n > SECTIONS_MAX || len < HEADER + GLOBAL + (size_t)n * MAP)
		goto bad;
	for (uint32_t i = 0; i < n; i++) {
		const uint8_t *m = fw + HEADER + GLOBAL + i * MAP;
		uint32_t at = btfw_le32(m + 4), size = btfw_le32(m + MAP_SPEC + 4);
		if (size && (at > len || size > len - at))
			goto bad;
		sent += size != 0;
	}
	if (sent)
		return (int)n;
bad:
	btfw_say(b, "%s is not a MediaTek firmware file, or not a whole one", b->files[0]);
	return -1;
}

static int section(struct btfw *b, const uint8_t *map, const uint8_t *fw)
{
	uint8_t ask[1 + SPEC] = { 0 };
	const uint8_t *p = fw + btfw_le32(map + 4);
	uint32_t left = btfw_le32(map + MAP_SPEC + 4);
	int r;
	memcpy(ask + 1, map + MAP_SPEC, SPEC);
	for (int i = 0;; i++) {
		r = wmt(b, OP_PATCH, 0, ask, sizeof ask);
		if (r < 0 || r == HAVE)
			return r < 0 ? r : 0;
		if (r != HAVE_BUSY)
			break;
		if (i == 19)
			return BTFW_TIMEOUT;
		b->ops->sleep(b->ctx, 100);     /* the Wi-Fi half may be loading at this moment */
	}
	for (bool first = true; left; first = false) {
		uint8_t n = left > PIECE ? PIECE : (uint8_t)left;
		r = wmt(b, OP_PATCH, first ? 1 : left == n ? 3 : 2, p, n);
		if (r < 0 || r == HAVE_BUSY)
			return r < 0 ? r : -1;
		p += n;
		left -= n;
		b->sent += n;
	}
	return 0;
}

/* the Bluetooth half back to where it was after power on; Wi-Fi is not touched */
static void subsystem_reset(struct btfw *b)
{
	uint32_t v;
	if (b->chip == 0x7922) {
		if (uget(b, REG_RST, &v) || uput(b, REG_RST, v | 0x2020) || uput(b, REG_EP_RST, 0x10001) || uget(b, REG_RST, &v) ||
		    uput(b, REG_RST, v | 1))
			return;
		b->ops->sleep(b->ctx, 100);
	} else if (b->chip == 0x7925) {
		if (uget(b, REG_RST_V3, &v) || uput(b, REG_RST_V3, v | 0x20) || uget(b, REG_RST_V3, &v) ||
		    uput(b, REG_RST_V3, (v & 0xffff00ff) | 0x2000) || uput(b, REG_EP_RST, 0x10001) || uget(b, REG_RST_V3, &v) ||
		    uput(b, REG_RST_V3, v | 1) || uput(b, REG_INT, 0xff) || uget(b, REG_INT, &v) || uput(b, REG_INT1, 0xff) ||
		    uget(b, REG_INT1, &v))
			return;
		b->ops->sleep(b->ctx, 100);
	} else {
		if (uput(b, REG_EP_RST, 0x10001) || uget(b, REG_WDT, &v) || uput(b, REG_RST, 1) || uput(b, REG_INT, 0xff) ||
		    uget(b, REG_INT, &v) || uput(b, REG_INT1, 0xff) || uget(b, REG_INT1, &v))
			return;
		b->ops->sleep(b->ctx, 20);
		if (uput(b, REG_RST, 0) || uget(b, REG_RST, &v))
			return;
	}
	for (int i = 0; i < 50; i++) {
		if (uget(b, REG_MISC, &v))
			return;
		if (v & 0x100)
			break;
		b->ops->sleep(b->ctx, 20);
	}
	if (b->chip == 0x7922)
		uput(b, REG_INT, 0xff);
}

int btfw_mtk_load(struct btfw *b)
{
	static const uint8_t on = 1;
	const uint8_t *fw;
	size_t len;
	int r = 0;
	if (!b->ops->file(b->ctx, b->files[0], &fw, &len))
		return -1;
	int n = btfw_mtk_check(b, fw, len);
	if (n < 0)
		return -1;
	b->sent = 0;
	for (int i = 0; i < n && !r; i++) {
		const uint8_t *map = fw + HEADER + GLOBAL + i * MAP;
		if (btfw_le32(map + MAP_SPEC + 4))
			r = section(b, map, fw);
	}
	if (!r) {
		b->ops->sleep(b->ctx, 100);
		r = uput(b, REG_EP_RST, 0x10001);
	}
	if (!r)
		r = wmt(b, OP_FUNC, 0, &on, 1);
	if (r > 0) {
		/* Linux does not look at this answer with these chips, so a chip that works may well say it: an HCI reset, which
		 * every controller that is on answers, decides */
		const uint8_t *state;
		int m = btfw_command(b, 0x0c03, NULL, 0, false, &state);
		btfw_say(b, "the controller says that it is not on (%d), and %s", r, m >= 1 && !state[0] ? "is" : "does not answer a reset either");
		r = m >= 1 && !state[0] ? 0 : -1;
	}
	if (r < 0) {
		subsystem_reset(b);
		return r;
	}
	btfw_say(b, "MediaTek MT%04x: %u bytes sent%s", b->chip & 0xffff, b->sent, b->sent ? "" : ", it had its firmware already");
	return 0;
}
