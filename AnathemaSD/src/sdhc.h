/*	$OpenBSD: sdhcvar.h,v 1.18 2024/08/06 14:33:50 kettenis Exp $	*/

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

/* One slot of a standard SD host controller. Derived from OpenBSD's sdhc(4); every call comes from the slot's one thread. */
#pragma once
#include "sd_os.h"
#include "sdcard.h"

#define SDHC_F_NOPWR0	(1 << 0)	/* ENE: breaks when the bus power is set to 0 V */
#define SDHC_F_RICOH	(1 << 1)	/* R5U822/R5U823: wants SD 2.0 mode and a 50 MHz base clock */
#define SDHC_F_GL9755	(1 << 2)
#define SDHC_F_NODMA	(1 << 3)	/* the PCI function doesn't promise DMA */

#define SDHC_ADMA_PIECE	0x8000
#define SDHC_ADMA_BYTES	((SDCARD_CHUNK / SDHC_ADMA_PIECE + 1) * 8)

class SDHCHost : public SDHost {
public:
	/* `data` holds SDCARD_CHUNK bytes and `desc` SDHC_ADMA_BYTES, both in one piece below 4 GB */
	void init(struct sd_os *os, uint32_t flags, uint8_t *data, uint64_t dataPA, uint32_t *desc, uint64_t descPA);
	int  attach();                  /* reads what the slot can do; SD_ENXIO: nothing for us here */
	int  start();                   /* reset, our limits in; also after waking up */
	void quiet();                   /* no card power, no clock, no interrupt, no transfer */
	static void pciQuirks(struct sd_os *os, uint32_t flags);        /* before start(), at every start and wake-up */

	bool present() override;
	bool cardChanged() override;
	bool writable() override;
	int  power(bool on) override;
	int  clock(uint32_t khz, bool highSpeed) override;
	void width4(bool on) override;
	int  command(struct sd_cmd *c) override;
	uint8_t *buffer() override { return fData; }
	bool canHighSpeed() override { return (fCaps & (1U << 21)) != 0; }
	void idleWait(uint32_t ms);     /* until a card comes or goes, `ms` at most */
	bool usesDMA() const { return fDMA; }
	uint32_t version() const { return fVersion; }
	uint32_t caps() const { return fCaps; }
	uint32_t baseKHz() const { return fBaseKHz; }

private:
	int  softReset(uint8_t mask);
	int  waitState(uint32_t mask, uint32_t ms);
	int  waitIntr(uint32_t want, uint32_t ms);
	int  pio(struct sd_cmd *c);
	void intr();
	void glClock(uint32_t khz);

	struct sd_os *fOS;
	uint32_t fFlags, fCaps, fBaseKHz, fVersion;
	uint8_t *fData;
	uint32_t *fDesc;
	uint64_t fDataPA, fDescPA;
	uint32_t fStatus, fError;       /* taken from the status registers and not used yet */
	bool fDMA, fChanged;
};
