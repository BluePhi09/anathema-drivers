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
 * Intel: which firmware the controller wants, and how it gets it. After FreeBSD's usr.sbin/bluetooth/iwmbtfw
 * (iwmbt_hw.c, iwmbt_fw.c, main.c). Differences on purpose:
 *  - a file is checked to its end, and its boot address found, before the first byte goes to the chip;
 *  - answers on the bulk endpoint with an error status end the download at once;
 *  - the settings (.ddc) are those that belong to the firmware sent, so that both names are known beforehand.
 */
#include "btfw.h"
#ifdef KERNEL
#include <libkern/libkern.h>
#else
#include <stdio.h>
#endif
#include <string.h>

enum { KIND_BSEQ = 1, KIND_SFI, KIND_SFI_TLV };

#define RSA_LEN         644u
#define ECDSA_LEN       320u
#define CSS_VERSION     8u
/* the answer to fc0d: status, otp format, content, patch, dev_revid (2), secure boot, key from header, key type, otp lock,
 * api lock, debug lock, address (6), min build, week, year, limited_cce, unlocked state */
#define BOOT_PARAMS_LEN         23
#define BOOT_PARAMS_REVID       4
#define BOOT_PARAMS_CCE         21

static int tlv_find(const uint8_t *p, int len, int type, uint8_t size, uint32_t *v)
{
	/* p[0] is the status */
	for (int i = 1; i + 2 <= len;) {
		uint8_t t = p[i], l = p[i + 1];
		i += 2;
		if (i + l > len)
			return -1;
		if (t == type && l == size) {
			*v = 0;
			for (int n = 0; n < size; n++)
				*v |= (uint32_t)p[i + n] << 8 * n;
			return 1;
		}
		i += l;
	}
	return 0;
}

static uint32_t tlv_get(const uint8_t *p, int len, uint8_t type, uint8_t size)
{
	uint32_t v = 0;
	return tlv_find(p, len, type, size, &v) == 1 ? v : 0;
}

/* true: every element ends inside the answer */
static bool tlv_ok(const uint8_t *p, int len)
{
	uint32_t v;
	return len >= 1 && p[0] == 0 && tlv_find(p, len, -1, 0, &v) >= 0;
}

/* `base`.sfi and .ddc into b->files; false: linux-firmware has none of that name */
static bool want(struct btfw *b, const char *base)
{
	char n[BTFW_NAME_MAX];
	snprintf(n, sizeof n, "%s.sfi", base);
	const char *r = btfw_real_name(n);
	if (!b->ops->known(b->ctx, r)) {
		btfw_say(b, "there is no firmware %s for this Intel controller (newer ones need an intermediate loader we do not have)", n);
		return false;
	}
	snprintf(b->files[0], BTFW_NAME_MAX, "%s", r);
	b->nfiles = 1;
	snprintf(n, sizeof n, "%s.ddc", base);
	r = btfw_real_name(n);
	if (b->ops->known(b->ctx, r))
		snprintf(b->files[b->nfiles++], BTFW_NAME_MAX, "%s", r);
	return true;
}

static enum btfw_state identify_7260(struct btfw *b, const uint8_t *v)
{
	char n[BTFW_NAME_MAX];
	/* status, platform, variant, revision, fw variant, fw revision, build, week, year, patch number */
	if (v[9] > 0)
		return BTFW_RUNNING;
	b->kind = KIND_BSEQ;
	snprintf(n, sizeof n, "ibt-hw-%x.%x.%x-fw-%x.%x.%x.%x.%x.bseq", v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8]);
	if (!b->ops->known(b->ctx, n))
		snprintf(n, sizeof n, "ibt-hw-%x.%x.bseq", v[1], v[2]);
	if (!b->ops->known(b->ctx, n))
		return BTFW_RUNNING;    /* works without, as far as it goes */
	snprintf(b->files[0], BTFW_NAME_MAX, "%s", n);
	b->nfiles = 1;
	return BTFW_NEEDS;
}

static enum btfw_state identify_8260(struct btfw *b)
{
	const uint8_t *v;
	uint8_t hw[10];
	char base[BTFW_NAME_MAX];
	int n = btfw_command(b, 0xfc05, 0, 0, false, &v);
	if (n != 10 || v[0])
		return BTFW_FAILED;
	memcpy(hw, v, sizeof hw);
	if (hw[4] == 0x23)
		return BTFW_RUNNING;
	if (hw[4] != 0x06) {
		btfw_say(b, "Intel controller in unknown state %02x", hw[4]);
		return BTFW_REFUSED;
	}
	n = btfw_command(b, 0xfc0d, 0, 0, false, &v);
	if (n < BOOT_PARAMS_LEN || v[0])
		return BTFW_FAILED;
	if (v[BOOT_PARAMS_CCE]) {
		btfw_say(b, "Intel controller wants another way of loading (%u)", v[BOOT_PARAMS_CCE]);
		return BTFW_REFUSED;
	}
	b->kind = KIND_SFI;
	b->hw_variant = hw[2];
	b->sbe_type = 0;
	switch (hw[2]) {
	case 0x0b:
	case 0x0c:
		snprintf(base, sizeof base, "ibt-%u-%u", hw[2], btfw_le16(v + BOOT_PARAMS_REVID));
		break;
	case 0x11:
	case 0x12:
	case 0x13:
	case 0x14:
		snprintf(base, sizeof base, "ibt-%u-%u-%u", hw[2], hw[3], hw[5]);
		break;
	default:
		btfw_say(b, "unknown Intel controller %02x", hw[2]);
		return BTFW_REFUSED;
	}
	return want(b, base) ? BTFW_NEEDS : BTFW_REFUSED;
}

static unsigned pack_top(uint32_t x)
{
	return (x & 0x0f000000) >> 16 | (x & 0xf) << 12 | (x & 0xff0) >> 4;
}

static enum btfw_state identify_tlv(struct btfw *b, const uint8_t *v, int n)
{
	char base[BTFW_NAME_MAX];
	uint32_t image = tlv_get(v, n, 0x1c, 1), cce = tlv_get(v, n, 0x2e, 1), sbe = tlv_get(v, n, 0x2f, 1);
	if (image == 3)
		return BTFW_RUNNING;
	if (image != 1 || cce || sbe > 1) {
		btfw_say(b, "Intel controller in state %u, loading %u, key type %u: not supported", image, cce, sbe);
		return BTFW_REFUSED;
	}
	b->kind = KIND_SFI_TLV;
	b->hw_variant = tlv_get(v, n, 0x12, 4) >> 16 & 0x3f;
	b->sbe_type = (uint8_t)sbe;
	snprintf(base, sizeof base, "ibt-%04x-%04x", pack_top(tlv_get(v, n, 0x10, 4)), pack_top(tlv_get(v, n, 0x11, 4)));
	return want(b, base) ? BTFW_NEEDS : BTFW_REFUSED;
}

enum btfw_state btfw_intel_identify(struct btfw *b)
{
	static const uint8_t all = 0xff;
	const uint8_t *v;
	int n;
	/* the first command after power on makes the 7260 class report no free command slot: let that be this one */
	if (b->reset_first && btfw_command(b, 0x0c03, 0, 0, false, 0) < 0)
		return BTFW_FAILED;
	n = btfw_command(b, 0xfc05, &all, 1, false, &v);
	if (n < 1 || v[0])
		return BTFW_FAILED;
	if (n == 10 && v[1] == 0x37) {
		if (v[2] == 0x07 || v[2] == 0x08) {
			/* the parameter is a new one: ask these as they know it */
			n = btfw_command(b, 0xfc05, 0, 0, false, &v);
			return n == 10 && !v[0] ? identify_7260(b, v) : BTFW_FAILED;
		}
		return identify_8260(b);
	}
	if (!tlv_ok(v, n))
		return BTFW_FAILED;
	uint32_t bt = tlv_get(v, n, 0x12, 4);
	if ((bt >> 8 & 0xff) != 0x37) {
		btfw_say(b, "unknown Intel platform %02x", bt >> 8 & 0xff);
		return BTFW_REFUSED;
	}
	return (bt >> 16 & 0x3f) < 0x17 ? identify_8260(b) : identify_tlv(b, v, n);
}

static int manufacturer(struct btfw *b, uint8_t on, uint8_t how)
{
	uint8_t p[2] = { on, how };
	const uint8_t *r;
	int n = btfw_command(b, 0xfc11, p, 2, true, &r);
	return n < 0 ? -1 : 0;
}

static int event_mask(struct btfw *b)
{
	static const uint8_t mask[8] = { 0x87, 0x0c };
	return btfw_command(b, 0xfc52, mask, 8, true, 0) < 0 ? -1 : 0;
}

/* records: 1, a command; 2, an event that has to come exactly like that. `send` false: only look at the file.
 * < 0: error, 1: the chip has patches to switch on, 0: none */
static int bseq(struct btfw *b, const uint8_t *p, size_t len, bool send)
{
	size_t i = 0;
	int patches = 0;
	while (i < len) {
		if (len - i < 4 || p[i] != 1 || len - i - 4 < p[i + 3])
			return -1;
		const uint8_t *cmd = p + i + 1;
		uint32_t n = 3u + cmd[2];
		if (btfw_le16(cmd) == 0xfc8e)
			patches = 1;
		if (send && b->ops->control(b->ctx, cmd, n, BTFW_CMD_MS) < 0)
			return -1;
		i += 1 + n;
		while (i < len && p[i] == 2) {
			if (len - i < 3 || len - i - 3 < p[i + 2])
				return -1;
			const uint8_t *e = p + i + 1;
			n = 2u + e[1];
			if (send && (btfw_event(b, BTFW_CMD_MS) != (int)n || memcmp(b->evt + 2, e + 2, n - 2))) {
				btfw_say(b, "the answer to command %04x is not the one in the file", btfw_le16(cmd));
				return -1;
			}
			i += 1 + n;
		}
	}
	return patches;
}

static int load_bseq(struct btfw *b)
{
	const uint8_t *p;
	size_t len;
	if (!b->ops->file(b->ctx, b->files[0], &p, &len) || !len || bseq(b, p, len, false) < 0)
		return -1;
	if (manufacturer(b, 1, 0) < 0)
		return -1;
	int r = bseq(b, p, len, true);
	if (r < 0) {
		manufacturer(b, 0, 1);          /* a cold restart: as if nothing had been sent */
		return -1;
	}
	if (manufacturer(b, 0, r ? 2 : 0) < 0)
		return -1;
	/* it runs: what follows is nice to have */
	if (manufacturer(b, 1, 0) == 0) {
		event_mask(b);
		manufacturer(b, 0, 0);
	}
	return 0;
}

/* a piece of the file, at most 252 bytes, and the chip's word for it */
static int piece(struct btfw *b, uint8_t type, const uint8_t *data, uint32_t len)
{
	uint8_t buf[4 + 252], in[2 + 255];
	buf[0] = 0x09;
	buf[1] = 0xfc;
	buf[2] = (uint8_t)(len + 1);
	buf[3] = type;
	memcpy(buf + 4, data, len);
	int n = b->ops->bulk_out(b->ctx, buf, 4 + len, BTFW_CMD_MS);
	if (n != (int)(4 + len))
		return -1;
	n = b->ops->bulk_in(b->ctx, in, sizeof in, BTFW_CMD_MS);
	if (n < 0)
		return -1;
	if (n >= 6 && in[0] == 0x0e && btfw_le16(in + 3) == 0xfc09 && in[5]) {
		btfw_say(b, "a piece of type %u was refused with %02x", type, in[5]);
		return -1;
	}
	return 0;
}

int btfw_intel_check(struct btfw *b, const uint8_t *fw, size_t len, uint32_t *body, uint32_t *boot_param)
{
	bool boot = false;
	if (b->hw_variant <= 0x14) {
		*body = RSA_LEN;
		if (len < *body || btfw_le32(fw + CSS_VERSION) != 0x00010000 || b->sbe_type)
			return -1;
	} else if (b->hw_variant >= 0x17) {
		*body = RSA_LEN + ECDSA_LEN;
		if (len < *body || fw[RSA_LEN] != 0x06 || btfw_le32(fw + RSA_LEN + CSS_VERSION) != 0x00020000)
			return -1;
	} else
		return -1;
	for (size_t i = *body; len - i >= 3; i += 3u + fw[i + 2]) {
		if (len - i - 3 < fw[i + 2])
			return -1;
		if (btfw_le16(fw + i) == 0xfc0e && fw[i + 2] >= 4) {
			*boot_param = btfw_le32(fw + i + 3);
			boot = true;
		}
	}
	return boot ? 0 : -1;
}

static int send_sfi(struct btfw *b, const uint8_t *fw, size_t len, uint32_t body)
{
	static const struct { uint16_t at; uint8_t type, len; } rsa[] = {
		{ 0, 0, 128 }, { 128, 3, 128 }, { 256, 3, 128 }, { 388, 2, 128 }, { 516, 2, 128 }
	}, ecdsa[] = {
		{ 644, 0, 128 }, { 772, 3, 96 }, { 868, 2, 96 }
	};
	for (unsigned i = 0; i < (b->sbe_type ? 3u : 5u); i++) {
		uint32_t at = b->sbe_type ? ecdsa[i].at : rsa[i].at, n = b->sbe_type ? ecdsa[i].len : rsa[i].len;
		if (piece(b, b->sbe_type ? ecdsa[i].type : rsa[i].type, fw + at, n) < 0)
			return -1;
	}
	/* whole commands until their length is a multiple of four; pieces in between are full ones */
	size_t sent = body, ready = 0;
	while (len - sent - ready >= 3) {
		ready += 3u + fw[sent + ready + 2];
		while (ready >= 252) {
			if (piece(b, 1, fw + sent, 252) < 0)
				return -1;
			sent += 252;
			ready -= 252;
		}
		if (ready && ready % 4 == 0) {
			if (piece(b, 1, fw + sent, (uint32_t)ready) < 0)
				return -1;
			sent += ready;
			ready = 0;
		}
	}
	return 0;
}

static int send_ddc(struct btfw *b, const uint8_t *p, size_t len)
{
	for (size_t i = 0; i < len; i += 1u + p[i]) {
		uint32_t n = 1u + p[i];
		const uint8_t *r;
		if (n > 255 || n > len - i)
			return -1;
		int e = btfw_command(b, 0xfc8b, p + i, (uint8_t)n, true, &r);
		if (e < 0)
			return -1;
	}
	return 0;
}

static bool is_vendor(const struct btfw *b, uint8_t what)
{
	return b->evt[0] == 0xff && b->evt_len >= 3 && b->evt[2] == what;
}

static int vendor_event(struct btfw *b, uint8_t what, uint32_t ms)
{
	uint64_t end = b->ops->now_ms(b->ctx) + ms;
	int n;
	do {
		uint64_t now = b->ops->now_ms(b->ctx);
		n = now < end ? btfw_event(b, (uint32_t)(end - now)) : BTFW_TIMEOUT;
	} while (n >= 0 && !is_vendor(b, what));
	return n;
}

static int load_sfi(struct btfw *b)
{
	const uint8_t *p;
	size_t len;
	uint32_t body, boot;
	int n;
	if (!b->ops->file(b->ctx, b->files[0], &p, &len) || btfw_intel_check(b, p, len, &body, &boot) < 0) {
		btfw_say(b, "%s is not for this controller", b->files[0]);
		return -1;
	}
	if (send_sfi(b, p, len, body) < 0)
		return -1;
	n = vendor_event(b, 0x06, BTFW_LOADED_MS);
	if (n < 0) {
		btfw_say(b, "the controller does not say that %s has arrived (%d)", b->files[0], n);
		return -1;
	}
	uint8_t reset[8] = { 0, 0, 0, 1, (uint8_t)boot, (uint8_t)(boot >> 8), (uint8_t)(boot >> 16), (uint8_t)(boot >> 24) };
	n = btfw_command(b, 0xfc01, reset, 8, true, 0);
	if (n >= 0 && !is_vendor(b, 0x02))
		n = vendor_event(b, 0x02, BTFW_CMD_MS);
	if (n < 0) {
		btfw_say(b, "%s did not start", b->files[0]);
		return -1;
	}
	/* it runs: what follows is nice to have */
	if (b->nfiles > 1 && b->ops->file(b->ctx, b->files[1], &p, &len) && send_ddc(b, p, len) < 0)
		btfw_say(b, "the settings in %s were not taken", b->files[1]);
	event_mask(b);
	return 0;
}

int btfw_intel_load(struct btfw *b)
{
	return b->kind == KIND_BSEQ ? load_bseq(b) : load_sfi(b);
}
