/*	$OpenBSD: sdmmc_mem.c,v 1.39 2026/06/12 03:56:30 mglocker Exp $	*/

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


/* SD memory cards at 3.3 V: identification, 4 data lines, 50 MHz, blocks. Derived from OpenBSD's sdmmc.c and sdmmc_mem.c. */
#include "sdcard.h"
typedef uint8_t u_int8_t;
typedef uint32_t u_int32_t;
#include "sdmmcreg.h"

#define R1_OUT_OF_RANGE		(1U << 31)
#define R1_WP_VIOLATION		(1U << 26)
#define R1_LOCKED		(1U << 25)
#define R1_ERRORS		0xfdf98000U     /* every "error" bit of the card status (Physical Layer Specification, 4.10.1) */
#define R1_STATE(r)		((r) >> 9 & 15)
enum { STATE_TRAN = 4, STATE_DATA = 5, STATE_RCV = 6, STATE_PRG = 7 };

int SDCard::cmd(uint32_t op, uint32_t arg, uint32_t flags, uint32_t *resp)
{
	struct sd_cmd c = {};
	c.op = op; c.arg = arg; c.flags = flags;
	int e = fHost->command(&c);
	if (resp) for (int i = 0; i < 4; i++) resp[i] = c.resp[i];
	return e;
}

int SDCard::acmd(uint32_t op, uint32_t arg, uint32_t flags, uint32_t *resp)
{
	uint32_t r[4];
	int e = cmd(MMC_APP_CMD, MMC_ARG_RCA(fRCA), SD_R1, r);
	if (e) return e;
	if (!(r[0] & MMC_R1_APP_CMD)) return SD_ENXIO;                  /* Card does not support application commands. */
	return cmd(op, arg, flags, resp);
}

/* SCR and switch status: a few bytes over the data lines, into the host's buffer. */
int SDCard::readRegister(bool app, uint32_t op, uint32_t arg, uint32_t bytes)
{
	struct sd_cmd c = {};
	uint32_t r[4];
	if (app) {
		int e = cmd(MMC_APP_CMD, MMC_ARG_RCA(fRCA), SD_R1, r);
		if (e) return e;
	}
	c.op = op; c.arg = arg; c.flags = SD_R1 | SD_CMD_READ;
	c.blklen = bytes; c.blocks = 1;
	return fHost->command(&c);
}

/* A write is over when the card says so; until then its data lines are busy. `errors`: what the card complains about. */
int SDCard::waitReady(uint32_t ms, uint32_t *errors)
{
	uint64_t end = sdNow() + ms * 1000ULL;
	for (uint32_t n = 0;; n++) {
		uint32_t r[4];
		uint64_t now = sdNow();
		int e = cmd(MMC_SEND_STATUS, MMC_ARG_RCA(fRCA), SD_R1, r);
		if (e) return e;
		if (errors) *errors |= r[0] & R1_ERRORS;
		if ((r[0] & MMC_R1_READY_FOR_DATA) && R1_STATE(r[0]) == STATE_TRAN) return SD_OK;
		if (now > end) return SD_ETIMEDOUT;
		if (n < 20) sdDelay(50); else sdSleep(1);
	}
}

SDAlive::State SDAlive::look(SDHost *host)
{
	if (fUp) {
		/* One odd value is no proof. */
		for (int i = 0; i < 3; i++) if (host->answers() && host->started()) {
			if (fLooks < 20) fLooks++; else fPause = 1;
			return UP;
		}
		lost();
	}
	if (fWait) { fWait--; return DOWN; }
	host->hush(true);
	fUp = host->answers() && !host->start();
	host->hush(false);
	fLooks = 0;
	fWait = fPause - 1;
	if (fPause < 64) fPause *= 2;
	return fUp ? AGAIN : DOWN;
}

void SDFlap::offline(uint64_t now)
{
	fShort = now - fSince < 3000000 ? fShort + 1 : 0;
	uint32_t n = fShort > 3 ? fShort - 3 : 0;
	fUntil = n ? now + (n < 4 ? 1000000ULL << n : 8000000) : 0;
}

const uint8_t SDRetry::fPauses[3] = { 20, 60, 180 };

int SDCard::identify()
{
	uint32_t r[4], ocr;
	int e;
	fBlocks = 0; fRCA = 0; fHC = fReadOnly = fWide = false; fKHz = 0; fName[0] = 0;

	(void)fHost->cardChanged();                                     /* from here on: is it still the same card? */
	sdSleep(250);                                                   /* contacts settle while it is pushed in */
	fHost->width4(false);
	if ((e = fHost->power(true)) || (e = fHost->clock(400, false))) return e;
	sdSleep(10);

	/* Send CMD8 for SD 2.0 and later: without it a card above 2 GB stays silent. */
	(void)cmd(MMC_GO_IDLE_STATE, 0, SD_R0, NULL);
	sdSleep(1);
	bool v2 = !cmd(SD_SEND_IF_COND, 0x1aa, SD_R7, r) && (r[0] & 0xfff) == 0x1aa;
	if ((e = acmd(SD_APP_OP_COND, 0, SD_R3, r))) return e == SD_ENXIO ? e : SD_EINVAL;      /* MMC, SDIO: not for us */
	ocr = r[0] & (MMC_OCR_3_2V_3_3V | MMC_OCR_3_3V_3_4V);
	if (!ocr) return SD_EINVAL;
	for (int i = 0; !(r[0] & MMC_OCR_MEM_READY); i++) {
		if (i == 100) return SD_ETIMEDOUT;
		if (i) sdSleep(10);
		if ((e = acmd(SD_APP_OP_COND, ocr | (v2 ? MMC_OCR_HCS : 0), SD_R3, r))) return e;
	}
	fHC = v2 && (r[0] & MMC_OCR_HCS);

	if ((e = cmd(MMC_ALL_SEND_CID, 0, SD_R2, fCID))) return e;
	if ((e = cmd(SD_SEND_RELATIVE_ADDR, 0, SD_R6, r))) return e;
	fRCA = SD_R6_RCA(r);
	/* What macOS is told about the card stays for as long as it is in, so one misread register mustn't decide: a wrong size cuts
	   off its files, a wrong name makes it another card after sleep. */
	if ((e = cmd(MMC_SEND_CSD, MMC_ARG_RCA(fRCA), SD_R2, fCSD))) return e;
	if ((e = cmd(MMC_SEND_CSD, MMC_ARG_RCA(fRCA), SD_R2, r))) return e;
	for (int i = 0; i < 4; i++) if (r[i] != fCSD[i]) return SD_EIO;
	if ((e = cmd(MMC_SEND_CID, MMC_ARG_RCA(fRCA), SD_R2, r))) return e;
	if (!sameCard(r)) return SD_EIO;
	for (int i = 0; i < 5; i++) {
		char ch = (char)MMC_RSP_BITS(fCID, 96 - 8 * i, 8);
		fName[i] = ch >= ' ' && ch < 127 ? ch : 0;
		fName[i + 1] = 0;
	}

	uint64_t blocks;
	uint32_t ccc = SD_CSD_CCC(fCSD);
	if (SD_CSD_CSDVER(fCSD) == SD_CSD_CSDVER_2_0) blocks = (uint64_t)SD_CSD_V2_CAPACITY(fCSD);
	else if (SD_CSD_CSDVER(fCSD) == SD_CSD_CSDVER_1_0 && SD_CSD_READ_BL_LEN(fCSD) >= 9 && SD_CSD_READ_BL_LEN(fCSD) <= 11)
		blocks = (uint64_t)(SD_CSD_C_SIZE(fCSD) + 1) << (SD_CSD_C_SIZE_MULT(fCSD) + 2 + SD_CSD_READ_BL_LEN(fCSD) - 9);
	else return SD_EINVAL;
	/* Both say how the card counts, blocks or bytes. A wrong answer here would write to the wrong place. */
	if (fHC != (SD_CSD_CSDVER(fCSD) == SD_CSD_CSDVER_2_0)) return SD_EIO;
	int open = fHost->writable() + fHost->writable() + fHost->writable();
	fReadOnly = open < 2 || SD_CSD_PERM_WRITE_PROTECT(fCSD) || SD_CSD_TMP_WRITE_PROTECT(fCSD) || !(ccc & SD_CSD_CCC_BW);

	if ((e = cmd(MMC_SELECT_CARD, MMC_ARG_RCA(fRCA), SD_R1, r)) || (e = cmd(MMC_SEND_STATUS, MMC_ARG_RCA(fRCA), SD_R1, r))) return e;
	if (r[0] & R1_LOCKED) { sdLog("the card is locked with a password"); return SD_EINVAL; }
	if (!fHC && (e = cmd(MMC_SET_BLOCKLEN, SDCARD_BLOCK, SD_R1, r))) return e;
	fKHz = 25000;
	if ((e = fHost->clock(fKHz, false))) return e;

	const uint8_t *b = fHost->buffer();
	if ((e = readRegister(true, SD_APP_SEND_SCR, 0, 8))) return e;
	uint32_t spec = b[0] & 15;
	if (b[1] & SCR_SD_BUS_WIDTHS_4BIT) {
		if ((e = acmd(SD_APP_SET_BUS_WIDTH, SD_ARG_BUS_WIDTH_4, SD_R1, r))) return e;
		fHost->width4(fWide = true);
	}
	/* High speed: ask first, then switch, and believe only what the card answers. Bits 511..0 arrive highest first. */
	if (fHost->canHighSpeed() && spec >= SCR_SD_SPEC_VER_1_10 && (ccc & SD_CSD_CCC_SWITCH) &&
	    !readRegister(false, SD_SEND_SWITCH_FUNC, 0x00fffff1, 64) && (b[13] & 1 << SD_ACCESS_MODE_SDR25) &&
	    !readRegister(false, SD_SEND_SWITCH_FUNC, 0x80fffff1, 64) && (b[16] & 15) == SD_ACCESS_MODE_SDR25) {
		fKHz = 50000;
		if ((e = fHost->clock(fKHz, true))) return e;
	}
	fBlocks = blocks;
	if ((e = transfer(false, 0, 1))) fBlocks = 0;                   /* does it really read at this speed? */
	return e;
}

int SDCard::once(bool write, uint64_t block, uint32_t count)
{
	struct sd_cmd c = {};
	uint32_t errors = 0;
	c.op = write ? (count > 1 ? MMC_WRITE_BLOCK_MULTIPLE : MMC_WRITE_BLOCK_SINGLE) : (count > 1 ? MMC_READ_BLOCK_MULTIPLE : MMC_READ_BLOCK_SINGLE);
	c.arg = (uint32_t)(fHC ? block : block << 9);
	c.flags = SD_R1 | (write ? 0 : SD_CMD_READ);
	c.blklen = SDCARD_BLOCK;
	c.blocks = count;
	int e = fHost->command(&c);
	if (e == SD_ENXIO) return e;
	errors = c.resp[0] & R1_ERRORS;
	/* Reading a status clears its error bits, so what CMD12 was told is told nobody else. Not every controller keeps the
	   answer: it counts only when it looks like one. */
	uint32_t st = R1_STATE(c.stopResp);
	if (st == STATE_DATA || st == STATE_RCV || st == STATE_PRG) errors |= c.stopResp & R1_ERRORS;
	if (!e) {
		e = waitReady(write ? 2000 : 500, &errors);
		if (e == SD_ENXIO) return e;
	}
	if (!write) errors &= ~R1_OUT_OF_RANGE;                         /* set for reading ahead over the card's end */
	if (errors & R1_WP_VIOLATION) return SD_EROFS;
	return e ? e : errors ? SD_EIO : SD_OK;
}

int SDCard::transfer(bool write, uint64_t block, uint32_t count)
{
	if (!count || count > fHost->maxBytes() / SDCARD_BLOCK || block >= fBlocks || count > fBlocks - block) return SD_EINVAL;
	if (write && fReadOnly) return SD_EROFS;
	int e = SD_OK;
	for (int i = 0; i < 3; i++) {
		e = once(write, block, count);
		if (e == SD_OK || e == SD_ENXIO || e == SD_EROFS) return e;
		fRetries++;
		/* The card may still be sending or waiting for data. */
		if (cmd(MMC_STOP_TRANSMISSION, 0, SD_R1, NULL) == SD_ENXIO) return SD_ENXIO;
		int w = waitReady(1000, NULL);
		if (w && w != SD_ENXIO) w = waitReady(1000, NULL);              /* the question itself can get lost as well */
		if (w) return w == SD_ENXIO ? w : e;                            /* never data for a card that is still busy */
		if (i == 1 && fKHz > 25000) {
			sdLog("%s: errors at %u MHz, going on at 25 MHz", fName, fKHz / 1000);
			fKHz = 25000;
			(void)fHost->clock(fKHz, true);
		}
	}
	return e;
}

bool SDCard::sameCard(const uint32_t cid[4]) const
{
	for (int i = 0; i < 4; i++) if (cid[i] != fCID[i]) return false;
	return true;
}
