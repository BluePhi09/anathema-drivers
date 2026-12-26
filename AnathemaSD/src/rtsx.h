/*	$OpenBSD: rtsxvar.h,v 1.6 2017/10/09 16:12:20 stsp Exp $	*/

/*
 * Copyright (c) 2006 Uwe Stuehler <uwe@openbsd.org>
 * Copyright (c) 2012 Stefan Sperling <stsp@openbsd.org>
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

/* Realtek's PCI Express card readers (10ec:52xx). Derived from OpenBSD's rtsx(4); every call comes from the slot's one thread. */
#pragma once
#include "sd_os.h"
#include "sdcard.h"

#define RTSX_F_5209	(1 << 0)
#define RTSX_F_5229	(1 << 1)	/* has the revision in DUMMY_REG */
#define RTSX_F_525A	(1 << 2)
#define RTSX_F_BOARD	(1 << 3)	/* config space says how the switches are wired */

#define RTSX_LIST_BYTES	1024
#define RTSX_DATA_BYTES	0x10000		/* OpenBSD's MAXPHYS: more in one piece nobody has tried */

struct RTSXChip { uint16_t id; uint8_t flags, bar; const char *name; };

class RTSXHost : public SDHost {
public:
	static const RTSXChip *find(uint32_t device);                   /* the PCI device number; NULL: not one of these */
	/* `data` holds RTSX_DATA_BYTES and `list` RTSX_LIST_BYTES, both in one piece below 4 GB */
	void init(struct sd_os *os, uint32_t flags, uint8_t *data, uint64_t dataPA, uint32_t *list, uint64_t listPA);

	bool present() override;
	bool cardChanged() override;
	bool writable() override;
	int  power(bool on) override;
	int  clock(uint32_t khz, bool highSpeed) override;
	void width4(bool on) override;
	int  command(struct sd_cmd *c) override;
	uint8_t *buffer() override { return fData; }
	uint32_t maxBytes() override { return RTSX_DATA_BYTES; }
	bool canHighSpeed() override { return true; }
	int  attach() override;
	int  start() override;
	void quiet() override;
	void idleWait(uint32_t ms) override;
	bool interrupted() override;
	bool answers() override;
	bool started() override { return !fGone; }

private:
	int  settle(uint8_t *val);
	int  haimr(uint32_t access, uint8_t *val);
	int  read(uint16_t reg, uint8_t *val);
	int  write(uint16_t reg, uint8_t mask, uint8_t val);
	int  clear(uint16_t reg, uint8_t bits) { return write(reg, bits, 0); }
	int  set(uint16_t reg, uint8_t bits) { return write(reg, bits, 0xff); }
	int  writePhy(uint8_t reg, uint16_t val);
	int  chipInit();
	int  powerOff();
	int  powerOn();
	void softReset();
	void add(uint32_t kind, uint16_t reg, uint8_t mask, uint8_t val);
	void send();
	void intr();
	bool finished(uint8_t want, bool data);
	int  wait(uint8_t want, bool data, uint32_t ms);
	int  exchange(uint32_t op, uint32_t arg, uint32_t flags, uint32_t *resp);
	int  move(struct sd_cmd *c);

	struct sd_os *fOS;
	uint32_t fFlags, fN, fStatus, fLevels;  /* fStatus: ends of lists taken from BIPR and not used yet; fLevels: BIPR as last read */
	uint8_t *fData;
	uint32_t *fList;
	uint64_t fDataPA, fListPA;
	bool fTypeC, fChanged, fGone, fStuck, fUnclean, fPowered;
};
