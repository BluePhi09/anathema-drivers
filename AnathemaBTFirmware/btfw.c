/* SPDX-License-Identifier: BSD-2-Clause */
/* btfw: what all makers share: commands, events, names. */
#include "btfw.h"
#include <stdarg.h>
#ifdef KERNEL
#include <libkern/libkern.h>
#include <string.h>
#else
#include <stdio.h>
#include <string.h>
#endif

void btfw_say(struct btfw *b, const char *fmt, ...)
{
	char s[160];
	va_list a;
	va_start(a, fmt);
	vsnprintf(s, sizeof s, fmt, a);
	va_end(a);
	b->ops->say(b->ctx, s);
}

void btfw_init(struct btfw *b, const struct btfw_ops *ops, void *ctx, enum btfw_maker maker, uint16_t product)
{
	memset(b, 0, sizeof *b);
	b->ops = ops;
	b->ctx = ctx;
	b->maker = maker;
	b->reset_first = maker == BTFW_INTEL && (product == 0x07dc || product == 0x0a2a || product == 0x0aa7);
}

enum btfw_state btfw_identify(struct btfw *b)
{
	enum btfw_state st;
	/* one lost or spoiled answer must not leave the chip off until somebody plugs it in again */
	for (int i = 0;; i++) {
		b->nfiles = 0;
		st = b->maker == BTFW_INTEL ? btfw_intel_identify(b) : b->maker == BTFW_REALTEK ? btfw_rtl_identify(b) :
		    b->maker == BTFW_MEDIATEK ? btfw_mtk_identify(b) : btfw_qca_identify(b);
		if (st != BTFW_FAILED || i == 2)
			return st;
		/* a late answer is not the next command's. A chip that was left searching never falls silent */
		uint64_t end = b->ops->now_ms(b->ctx) + 2 * BTFW_CMD_MS;
		while ((b->maker == BTFW_INTEL || b->maker == BTFW_REALTEK) && b->ops->now_ms(b->ctx) < end && btfw_event(b, 1000) > 0)
			;
	}
}

int btfw_settle(struct btfw *b)
{
	static const uint8_t cmd[3] = { 0x03, 0x0c, 0 };
	int n = -1;
	for (int i = 0; i < 2; i++) {
		if (b->ops->control(b->ctx, cmd, sizeof cmd, BTFW_CMD_MS) < 0)
			return -1;
		uint64_t now, end = b->ops->now_ms(b->ctx) + BTFW_CMD_MS;
		/* not btfw_event(): what comes first may be the rest of an event whose beginning somebody else has read */
		while ((now = b->ops->now_ms(b->ctx)) < end) {
			n = b->ops->event(b->ctx, b->evt, sizeof b->evt, (uint32_t)(end - now));
			if (n < 0)
				break;
			if (n == 6 && b->evt[0] == 0x0e && b->evt[1] == 4 && b->evt[3] == cmd[0] && b->evt[4] == cmd[1]) {
				b->evt_len = 0;
				return b->evt[5] ? -1 : 0;
			}
		}
		if (n < 0 && n != BTFW_TIMEOUT)
			return n;
	}
	return BTFW_TIMEOUT;
}

int btfw_load(struct btfw *b)
{
	return b->maker == BTFW_INTEL ? btfw_intel_load(b) : b->maker == BTFW_REALTEK ? btfw_rtl_load(b) :
	    b->maker == BTFW_MEDIATEK ? btfw_mtk_load(b) : btfw_qca_load(b);
}

int btfw_event(struct btfw *b, uint32_t ms)
{
	uint64_t end = b->ops->now_ms(b->ctx) + ms;
	b->evt_len = 0;
	for (;;) {
		uint64_t now = b->ops->now_ms(b->ctx);
		if (now >= end)
			return BTFW_TIMEOUT;
		int n = b->ops->event(b->ctx, b->evt + b->evt_len, (uint32_t)sizeof b->evt - b->evt_len, (uint32_t)(end - now));
		if (n < 0)
			return n;
		b->evt_len += (uint32_t)n;
		if (b->evt_len < 2)
			continue;
		uint32_t want = 2u + b->evt[1];
		if (b->evt_len > want) {
			btfw_say(b, "event %02x with %u bytes instead of %u", b->evt[0], b->evt_len, want);
			return -1;
		}
		if (b->evt_len == want)
			return (int)want;
	}
}

int btfw_command(struct btfw *b, uint16_t opcode, const uint8_t *data, uint8_t len, bool vendor, const uint8_t **ret)
{
	uint8_t cmd[3 + 255];
	cmd[0] = (uint8_t)opcode;
	cmd[1] = (uint8_t)(opcode >> 8);
	cmd[2] = len;
	if (len)
		memcpy(cmd + 3, data, len);
	int e = b->ops->control(b->ctx, cmd, 3u + len, BTFW_CMD_MS);
	if (e < 0) {
		btfw_say(b, "command %04x not taken (%d)", opcode, e);
		return e;
	}
	uint64_t end = b->ops->now_ms(b->ctx) + BTFW_CMD_MS;
	for (;;) {
		uint64_t now = b->ops->now_ms(b->ctx);
		int n = now < end ? btfw_event(b, (uint32_t)(end - now)) : BTFW_TIMEOUT;
		if (n < 0) {
			btfw_say(b, "command %04x: no answer (%d)", opcode, n);
			return n;
		}
		if (b->evt[0] == 0x0e && n >= 5 && btfw_le16(b->evt + 3) == opcode) {
			if (ret)
				*ret = b->evt + 5;
			return n - 5;
		}
		if (vendor && b->evt[0] == 0xff) {
			if (ret)
				*ret = b->evt + 2;
			return n - 2;
		}
		/* anything else belongs to an earlier command or tells of something we don't ask about */
	}
}

static const struct { const char *name, *real; } links[] = {
#include "btfw_links.h"
};

const char *btfw_real_name(const char *name)
{
	for (unsigned i = 0; i < sizeof links / sizeof links[0]; i++)
		if (!strcmp(links[i].name, name))
			return links[i].real;
	return name;
}
