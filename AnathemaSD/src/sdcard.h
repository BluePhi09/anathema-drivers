/*	$OpenBSD: sdmmcvar.h,v 1.34 2020/08/14 14:49:04 kettenis Exp $	*/

/*
 * Copyright (c) 2006 Uwe Stuehler <uwe@openbsd.org>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

/* An SD memory card, over any host that can send commands. Derived from OpenBSD's sdmmc(4). */
#pragma once
#include "sd_os.h"

#define SDCARD_BLOCK	512
#define SDCARD_CHUNK	(512 * SDCARD_BLOCK)	/* one command's worth: SDHC_BLOCK_COUNT_MAX blocks */

enum {
	SD_RSP_PRESENT = 1, SD_RSP_136 = 2, SD_RSP_CRC = 4, SD_RSP_IDX = 8,
	SD_R0 = 0, SD_R1 = SD_RSP_PRESENT | SD_RSP_CRC | SD_RSP_IDX, SD_R2 = SD_RSP_PRESENT | SD_RSP_136 | SD_RSP_CRC,
	SD_R3 = SD_RSP_PRESENT, SD_R6 = SD_R1, SD_R7 = SD_R1,
	SD_CMD_READ = 16,
};

struct sd_cmd {
	uint32_t op, arg, flags;
	uint32_t resp[4];               /* 136 bits: without the checksum byte, as sdmmcreg.h's MMC_RSP_BITS wants them */
	uint32_t blklen, blocks;        /* data goes through the host's buffer() */
	uint32_t stopResp;              /* R1 of the command that ended a transfer of several blocks */
};

class SDHost {
public:
	SDHost() { fHush = false; }
	void hush(bool on) { fHush = on; }      /* tries that repeat themselves don't log each time */
	virtual bool present() = 0;
	virtual bool cardChanged() = 0; /* was the card out since the last call? also when another one is in already */
	virtual bool writable() = 0;    /* the card's little switch */
	virtual int  power(bool on) = 0;
	virtual int  clock(uint32_t khz, bool highSpeed) = 0;
	virtual void width4(bool on) = 0;
	virtual int  command(struct sd_cmd *c) = 0;
	virtual uint8_t *buffer() = 0;
	virtual uint32_t maxBytes() { return SDCARD_CHUNK; }    /* one command's worth for this controller */
	virtual bool canHighSpeed() = 0;

	virtual int  attach() = 0;      /* reads what the slot can do; SD_ENXIO: nothing for us here */
	virtual int  start() = 0;       /* reset, our limits in; also after waking up */
	virtual void quiet() = 0;       /* no card power, no clock, no interrupt, no transfer */
	virtual void idleWait(uint32_t ms) = 0; /* until a card comes or goes, `ms` at most */
	virtual bool interrupted() = 0; /* from the interrupt itself: ours? Then no further one until the slot's thread asks for it. */
	virtual bool answers() = 0;     /* a controller without power, or one that is gone, reads all ones */
	virtual bool started() = 0;     /* still as start() left it? One that lost its power for a moment isn't */
protected:
	bool fHush;
};

/*
 * A controller can go away and come back under us: slow after waking, its power lost for a moment, a contact. Then it has to be
 * started again before it finds any card. Asked before every look at the slot, twice a second; tries that fail get rarer (half a
 * minute at the end) and say nothing.
 */
class SDAlive {
public:
	enum State { UP, AGAIN, DOWN };         /* AGAIN: usable, but whatever we knew about the card is gone */
	void init() { fUp = true; fLooks = 0; fWait = 0; fPause = 1; }
	void lost() { fUp = false; fWait = 0; }
	bool up() const { return fUp; }
	bool fit(SDHost *host) const { return fUp && host->answers() && host->started(); }      /* one that failed isn't, whatever it answers: without addresses some buses give zeros, not ones */
	State look(SDHost *host);
private:
	bool fUp;
	uint32_t fLooks, fWait, fPause;
};

/* A card that couldn't be used gets three more tries while it stays in, after about 10, 30 and 90 seconds: perhaps it was only a bad moment. */
class SDRetry {
public:
	void init() { fTries = fWait = 0; }
	void failed() { fWait = fTries < 3 ? fPauses[fTries++] : 0; }
	bool due() { return fWait && !--fWait; }        /* asked with every look, twice a second */
private:
	static const uint8_t fPauses[3];
	uint32_t fTries, fWait;
};

/*
 * A loose contact, or a controller with a fault, makes a card come and go several times a second, and each time macOS starts half a
 * dozen programs for it. After the fourth that stayed for less than three seconds it comes back only after 2, 4, then 8 seconds.
 */
class SDFlap {
public:
	void init() { fShort = 0; fSince = fUntil = 0; }
	void online(uint64_t now) { fSince = now; }
	void offline(uint64_t now);
	bool ready(uint64_t now) const { return now >= fUntil; }
private:
	uint32_t fShort;
	uint64_t fSince, fUntil;
};

class SDCard {
public:
	void init(SDHost *host) { fHost = host; fBlocks = 0; fRetries = 0; }
	int  identify();                /* power, find out what it is, fastest mode without 1.8 V. Never writes to the card. */
	int  transfer(bool write, uint64_t block, uint32_t count);      /* up to SDCARD_CHUNK, through the host's buffer() */
	void forget() { fBlocks = 0; }
	uint64_t blocks() const { return fBlocks; }
	bool readOnly() const { return fReadOnly; }
	bool sameCard(const uint32_t cid[4]) const;
	const uint32_t *cid() const { return fCID; }
	const char *name() const { return fName; }
	uint32_t khz() const { return fKHz; }
	bool wide() const { return fWide; }
	uint32_t retries() const { return fRetries; }

private:
	int  cmd(uint32_t op, uint32_t arg, uint32_t flags, uint32_t *resp);
	int  acmd(uint32_t op, uint32_t arg, uint32_t flags, uint32_t *resp);
	int  readRegister(bool app, uint32_t op, uint32_t arg, uint32_t bytes);
	int  waitReady(uint32_t ms, uint32_t *errors);
	int  once(bool write, uint64_t block, uint32_t count);
	SDHost *fHost;
	uint32_t fRCA, fCID[4], fCSD[4], fKHz, fRetries;
	uint64_t fBlocks;
	bool fHC, fReadOnly, fWide;
	char fName[8];
};
