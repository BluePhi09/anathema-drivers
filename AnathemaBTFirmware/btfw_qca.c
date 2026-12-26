/*-
 * Copyright (c) 2013 Adrian Chadd <adrian@freebsd.org>
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer,
 *    without modification.
 * 2. Redistributions in binary form must reproduce at minimum a disclaimer
 *    similar to the "NO WARRANTY" disclaimer below ("Disclaimer") and any
 *    redistribution must be conditioned upon including a substantially
 *    similar Disclaimer requirement for further binary redistribution.
 *
 * NO WARRANTY
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF NONINFRINGEMENT, MERCHANTIBILITY
 * AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL
 * THE COPYRIGHT HOLDERS OR CONTRIBUTORS BE LIABLE FOR SPECIAL, EXEMPLARY,
 * OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER
 * IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 * THE POSSIBILITY OF SUCH DAMAGES.
 */
/*
 * Qualcomm Atheros AR3012 and what is built alike. The requests, their order and the file names are those of FreeBSD's
 * usr.sbin/bluetooth/ath3kfw (ath3k_hw.c, main.c).
 * The chip takes two files, the patch for its ROM and the settings for its crystal: 20 bytes of each by a control transfer,
 * the rest over the bulk pipe, into memory that is empty again without power. Told to be the finished device it leaves the
 * bus and comes back with a release number above 1.
 * Unlike there: every answer is checked, and asked for until two are the same, since the wrong file for a chip is worse than none.
 */
#include "btfw.h"
#ifdef KERNEL
#include <libkern/libkern.h>
#else
#include <stdio.h>
#endif
#include <string.h>

enum {
	REQ_DOWNLOAD = 1, REQ_STATE = 5, REQ_NORMAL = 7, REQ_VERSION = 9, REQ_FINISH = 10,
	STATE_MODE = 0x3f, STATE_NORMAL = 0x0e, STATE_PATCHED = 0x80,
	HEAD = 20, PIECE = 4096, VERSION = 20, VERSION_CLOCK = 12, MS = 1000,
};

static int ask(struct btfw *b, uint8_t request, uint8_t *to, uint32_t len)
{
	uint8_t last[VERSION];
	bool have = false;
	for (int i = 0; i < 4; i++) {
		int n = b->ops->setup(b->ctx, 0xc0, request, 0, 0, to, len, MS);
		if (n != (int)len) {
			btfw_say(b, "request %u answered with %d instead of %u bytes", request, n, len);
			return -1;
		}
		if (have && !memcmp(last, to, len))
			return 0;
		memcpy(last, to, len);
		have = true;
	}
	btfw_say(b, "request %u: never the same answer twice", request);
	return -1;
}

static int tell(struct btfw *b, uint8_t request)
{
	return b->ops->setup(b->ctx, 0x40, request, 0, 0, 0, 0, MS);
}

enum btfw_state btfw_qca_identify(struct btfw *b)
{
	static const uint8_t mhz[] = { 26, 40, 19 };
	uint8_t v[VERSION], state;
	if (b->release > 1)
		return BTFW_RUNNING;
	if (ask(b, REQ_STATE, &state, 1) || ask(b, REQ_VERSION, v, sizeof v))
		return BTFW_FAILED;
	uint8_t clock = v[VERSION_CLOCK] < sizeof mhz ? mhz[v[VERSION_CLOCK]] : 0;
	b->chip = btfw_le32(v);
	b->build = btfw_le32(v + 4);
	snprintf(b->files[0], BTFW_NAME_MAX, "AthrBT_0x%08x.dfu", (unsigned)b->chip);
	snprintf(b->files[1], BTFW_NAME_MAX, "ramps_0x%08x_%u.dfu", (unsigned)b->chip, clock);
	b->nfiles = 2;
	if (b->ops->known(b->ctx, b->files[0]) && b->ops->known(b->ctx, b->files[1]))
		return BTFW_NEEDS;
	btfw_say(b, "Qualcomm ROM %08x, build %x, %u MHz, state %02x: no firmware for it", (unsigned)b->chip, (unsigned)b->build, clock, state);
	b->nfiles = 0;
	return BTFW_REFUSED;
}

static int send(struct btfw *b, const char *name, const uint8_t *p, size_t len)
{
	uint8_t head[HEAD];
	memcpy(head, p, HEAD);
	size_t at = HEAD, l = 0;
	int n = b->ops->setup(b->ctx, 0x40, REQ_DOWNLOAD, 0, 0, head, HEAD, MS);
	if (n == HEAD)
		do {
			l = len - at < PIECE ? len - at : PIECE;
			n = b->ops->bulk_out(b->ctx, p + at, (uint32_t)l, MS);
			at += l;
		} while (n == (int)l && at < len);
	if (l && n == (int)l)
		return 0;
	btfw_say(b, "%s not taken (%d at %zu)", name, n, at);
	return -1;
}

int btfw_qca_load(struct btfw *b)
{
	const uint8_t *patch, *settings;
	size_t plen, slen;
	uint8_t state;
	if (!b->ops->file(b->ctx, b->files[0], &patch, &plen) || !b->ops->file(b->ctx, b->files[1], &settings, &slen) || plen <= HEAD + 8 || slen <= HEAD) {
		btfw_say(b, "%s or %s is no firmware", b->files[0], b->files[1]);
		return -1;
	}
	uint32_t rom = btfw_le32(patch + plen - 8), build = btfw_le32(patch + plen - 4);
	if (rom != b->chip) {
		btfw_say(b, "%s is for %08x", b->files[0], (unsigned)rom);
		return -1;
	}
	if (ask(b, REQ_STATE, &state, 1))
		return -1;
	if (!(state & STATE_PATCHED)) {
		if (build <= b->build) {
			btfw_say(b, "the chip's own build %x is not older than build %x of %s", (unsigned)b->build, (unsigned)build, b->files[0]);
			return BTFW_NOT_NEEDED;
		}
		if (send(b, b->files[0], patch, plen))
			return -1;
	}
	if (send(b, b->files[1], settings, slen))
		return -1;
	/* From here on it has all it needs, and may leave the bus at any time: no answer is no fault any more. If it does not
	 * come back as the finished device, it is asked, and counted, from the beginning. */
	bool ready = false;
	for (int i = 0; !ready && i < 3; i++)
		if (!ask(b, REQ_STATE, &state, 1))
			ready = (state & STATE_MODE) == STATE_NORMAL || tell(b, REQ_NORMAL) >= 0;
	if (!ready) {
		btfw_say(b, "normal mode: no answer");
		return 0;
	}
	if (tell(b, REQ_FINISH) < 0)
		btfw_say(b, "last request: no answer");
	return 0;
}
