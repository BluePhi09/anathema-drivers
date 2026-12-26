/*	$OpenBSD: sdhc.c,v 1.78 2024/10/19 21:10:03 hastings Exp $	*/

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

/*
 * SD Host Controller driver based on the SD Host Controller Standard
 * Simplified Specification Version 1.00 (www.sdcard.com). Derived from OpenBSD's sdhc.c and sdhc_pci.c.
 * Different here: the status registers are only read by the slot's own thread, the interrupt just wakes it, so a lost
 * interrupt costs 10 ms and no transfer; every error bit ends a command (not the timeouts alone); every wait has an end.
 */
#include "sdhc.h"
#ifndef __packed
#define __packed __attribute__((packed))
#endif
#include "sdhcreg.h"

#define NINTR_WANT	(SDHC_CARD_REMOVAL | SDHC_CARD_INSERTION | SDHC_BUFFER_READ_READY | SDHC_BUFFER_WRITE_READY | \
			 SDHC_TRANSFER_COMPLETE | SDHC_COMMAND_COMPLETE)
#define SIGNALS		((uint32_t)SDHC_EINTR_STATUS_MASK << 16 | NINTR_WANT)

/* RICOH specific registers */
#define PCI_MODE_KEY		0xf9
#define PCI_MODE		0x150
#define  PCI_MODE_SD20		0x10
#define PCI_BASE_FREQ_KEY	0xfc
#define PCI_BASE_FREQ		0xe1

/* Genesys Logic GL9755 */
#define GL9755_PECONF		0x044
#define  GL9755_PECONF_LFCLK	(0x7 << 12)
#define  GL9755_PECONF_DMACLK	(1U << 29)
#define GL9755_PLL		0x064
#define  GL9755_PLL_DIR		(1U << 15)
#define  GL9755_PLL_SSC_EN	(1U << 31)
#define GL9755_PLLSSC		0x068
#define GL9755_SERDES		0x070
#define  GL9755_SERDES_SCP_DIS	(1U << 19)
#define GL9755_MISC		0x078
#define  GL9755_MISC_SSC_OFF	(1U << 26)
#define GL9755_WT		0x800

static void bits(struct sd_os *os, uint32_t reg, uint32_t clear, uint32_t set)
{
	sdCfgWrite(os, reg, 4, (sdCfgRead(os, reg, 4) & ~clear) | set);
}

void SDHCHost::pciQuirks(struct sd_os *os, uint32_t flags)
{
	if (flags & SDHC_F_RICOH) {
		/* Enable SD2.0 mode. */
		sdCfgWrite(os, PCI_MODE_KEY, 1, 0xfc);
		sdCfgWrite(os, PCI_MODE, 1, PCI_MODE_SD20);
		sdCfgWrite(os, PCI_MODE_KEY, 1, 0x00);
		/* Some SD/MMC cards don't work with the default base clock frequency of 200MHz.  Lower it to 50MHz. */
		sdCfgWrite(os, PCI_BASE_FREQ_KEY, 1, 0x01);
		sdCfgWrite(os, PCI_BASE_FREQ, 1, 50);
		sdCfgWrite(os, PCI_BASE_FREQ_KEY, 1, 0x00);
	}
	if (flags & SDHC_F_GL9755) {
		bits(os, GL9755_WT, 0, 1);
		bits(os, GL9755_PECONF, GL9755_PECONF_LFCLK | GL9755_PECONF_DMACLK, 0);
		bits(os, GL9755_SERDES, GL9755_SERDES_SCP_DIS, 0);      /* short circuit protection on */
		bits(os, GL9755_WT, 1, 0);
	}
}

void SDHCHost::glClock(uint32_t khz)
{
	bits(fOS, GL9755_WT, 0, 1);
	bits(fOS, GL9755_PLL, GL9755_PLL_DIR | GL9755_PLL_SSC_EN, 0);
	bits(fOS, GL9755_WT, 1, 0);
	if (khz != 50000) return;       /* the 100 and 208 MHz settings need 1.8 V modes, which we don't use */

	/* The clock is off before the PLL changes. */
	sdWrite(fOS, SDHC_CLOCK_CTL, 2, 0);
	bits(fOS, GL9755_WT, 0, 1);
	bool ssc = !(sdCfgRead(fOS, GL9755_MISC, 4) & GL9755_MISC_SSC_OFF);
	bits(fOS, GL9755_PLLSSC, 0xffff, 0x51ec);
	bits(fOS, GL9755_PLL, 0x1fU << 24 | GL9755_PLL_SSC_EN, 0xeU << 24 | (ssc ? GL9755_PLL_SSC_EN : 0));
	bits(fOS, GL9755_PLL, 0x3ff | 0x7 << 12 | GL9755_PLL_DIR, 0x244 | 0x3 << 12 | GL9755_PLL_DIR);
	bits(fOS, GL9755_WT, 1, 0);
	sdDelay(1000);
}

void SDHCHost::init(struct sd_os *os, uint32_t flags, uint8_t *data, uint64_t dataPA, uint32_t *desc, uint64_t descPA)
{
	fOS = os; fFlags = flags;
	fData = data; fDataPA = dataPA; fDesc = desc; fDescPA = descPA;
	fCaps = fBaseKHz = fVersion = fEnabled = fStatus = fError = 0;
	fDMA = fChanged = false;
}

int SDHCHost::attach()
{
	uint32_t v = sdRead(fOS, SDHC_HOST_CTL_VERSION, 2);
	fCaps = sdRead(fOS, SDHC_CAPABILITIES, 4);
	if (fCaps == 0 || fCaps == 0xffffffff) return SD_ENXIO;
	if (fCaps >> 30 == 1) return SD_ENXIO;                          /* soldered in: eMMC, not a reader */
	if (!(fCaps & (SDHC_VOLTAGE_SUPP_3_3V | SDHC_VOLTAGE_SUPP_3_0V))) return SD_ENXIO;
	fVersion = SDHC_SPEC_VERSION(v);
	fBaseKHz = fVersion >= SDHC_SPEC_V3 ? SDHC_BASE_FREQ_KHZ_V3(fCaps) : SDHC_BASE_FREQ_KHZ(fCaps);
	if (!fBaseKHz) { sdLog("the controller doesn't tell its base clock"); return SD_ENXIO; }
	fDMA = !(fFlags & SDHC_F_NODMA) && (fCaps & SDHC_ADMA2_SUPP) && fDescPA + SDHC_ADMA_BYTES <= 1ULL << 32 &&
	    fDataPA + SDCARD_CHUNK <= 1ULL << 32;
	return SD_OK;
}

int SDHCHost::softReset(uint8_t mask)
{
	if (!answers()) return SD_ENXIO;
	sdWrite(fOS, SDHC_SOFTWARE_RESET, 1, mask);
	for (int i = 0; i < 10000; i++) {
		if (!(sdRead(fOS, SDHC_SOFTWARE_RESET, 1) & mask)) return SD_OK;
		sdDelay(10);
	}
	if (!fHush) sdLog("reset 0x%x doesn't end", mask);
	return SD_ETIMEDOUT;
}

/* One after the other: some controllers do nothing at all when both are asked for in one write. */
void SDHCHost::freeLines()
{
	softReset(SDHC_RESET_CMD);
	softReset(SDHC_RESET_DAT);
}

int SDHCHost::start()
{
	sdWrite(fOS, SDHC_NINTR_SIGNAL_EN, 4, 0);
	int e = softReset(SDHC_RESET_ALL);
	if (e) return e;
	sdWrite(fOS, SDHC_TIMEOUT_CTL, 1, SDHC_TIMEOUT_MAX);
	sdWrite(fOS, SDHC_NINTR_STATUS, 4, 0xffffffff);
	sdWrite(fOS, SDHC_NINTR_STATUS_EN, 4, SIGNALS);
	fEnabled = sdRead(fOS, SDHC_NINTR_STATUS_EN, 4);                /* not every controller has all of them */
	if (!(fEnabled & SDHC_COMMAND_COMPLETE) || !answers()) return SD_ENXIO;
	fStatus = fError = 0;
	fChanged = true;
	return SD_OK;
}

void SDHCHost::quiet()
{
	sdWrite(fOS, SDHC_NINTR_SIGNAL_EN, 4, 0);
	freeLines();
	power(false);
	sdWrite(fOS, SDHC_CLOCK_CTL, 2, 0);
	softReset(SDHC_RESET_ALL);
	sdWrite(fOS, SDHC_NINTR_SIGNAL_EN, 4, 0);
	(void)sdRead(fOS, SDHC_NINTR_SIGNAL_EN, 4);
}

bool SDHCHost::answers() { return sdRead(fOS, SDHC_PRESENT_STATE, 4) != 0xffffffff; }
bool SDHCHost::started() { return fEnabled && sdRead(fOS, SDHC_NINTR_STATUS_EN, 4) == fEnabled; }

bool SDHCHost::present()
{
	uint32_t s = sdRead(fOS, SDHC_PRESENT_STATE, 4);
	return s != 0xffffffff && (s & (SDHC_CARD_INSERTED | SDHC_CARD_STATE_STABLE)) == (SDHC_CARD_INSERTED | SDHC_CARD_STATE_STABLE);
}

bool SDHCHost::writable() { return (sdRead(fOS, SDHC_PRESENT_STATE, 4) & SDHC_WRITE_PROTECT_SWITCH) != 0; }

bool SDHCHost::cardChanged()
{
	intr();
	bool c = fChanged;
	fChanged = false;
	return c;
}

int SDHCHost::power(bool on)
{
	if (!on || !(fFlags & SDHC_F_NOPWR0)) {
		/* Disable bus power before voltage change. */
		sdWrite(fOS, SDHC_CLOCK_CTL, 2, sdRead(fOS, SDHC_CLOCK_CTL, 2) & ~SDHC_SDCLK_ENABLE);
		if (!(fFlags & SDHC_F_NOPWR0)) sdWrite(fOS, SDHC_POWER_CTL, 1, 0);
		if (!on) return SD_OK;
		sdSleep(20);                                            /* the card forgets everything */
	}
	uint32_t v = (fCaps & SDHC_VOLTAGE_SUPP_3_3V) ? SDHC_VOLTAGE_3_3V : SDHC_VOLTAGE_3_0V;
	sdWrite(fOS, SDHC_POWER_CTL, 1, v << SDHC_VOLTAGE_SHIFT);
	sdWrite(fOS, SDHC_POWER_CTL, 1, v << SDHC_VOLTAGE_SHIFT | SDHC_BUS_POWER);
	sdSleep(10);
	/* The host may not support the voltage, or the slot switched the power off by itself. */
	return (sdRead(fOS, SDHC_POWER_CTL, 1) & SDHC_BUS_POWER) ? SD_OK : SD_ENXIO;
}

int SDHCHost::clock(uint32_t khz, bool highSpeed)
{
	if (fFlags & SDHC_F_GL9755) glClock(khz);
	sdWrite(fOS, SDHC_CLOCK_CTL, 2, 0);
	uint32_t hc = sdRead(fOS, SDHC_HOST_CTL, 1);
	sdWrite(fOS, SDHC_HOST_CTL, 1, highSpeed ? hc | SDHC_HIGH_SPEED : hc & ~SDHC_HIGH_SPEED);

	uint32_t reg, div;
	if (fVersion >= SDHC_SPEC_V3) {
		for (div = 0; div < SDHC_SDCLK_DIV_MAX_V3 && (div ? fBaseKHz / div : fBaseKHz) > khz; div += 2) ;
		reg = SDHC_SDCLK_DIV_V3(div / 2);
	} else {
		for (div = 1; div < SDHC_SDCLK_DIV_MAX && fBaseKHz / div > khz; div *= 2) ;
		reg = SDHC_SDCLK_DIV(div / 2);
	}
	sdWrite(fOS, SDHC_CLOCK_CTL, 2, reg | SDHC_INTCLK_ENABLE);
	for (int i = 0; !(sdRead(fOS, SDHC_CLOCK_CTL, 2) & SDHC_INTCLK_STABLE); i++) {
		if (i == 1000) { sdLog("the clock doesn't get stable"); return SD_ETIMEDOUT; }
		sdDelay(100);
	}
	sdWrite(fOS, SDHC_CLOCK_CTL, 2, reg | SDHC_INTCLK_ENABLE | SDHC_SDCLK_ENABLE);
	sdDelay(200);                                                   /* 74 clocks before the first command at 400 kHz */
	return SD_OK;
}

void SDHCHost::width4(bool on)
{
	uint32_t hc = sdRead(fOS, SDHC_HOST_CTL, 1) & ~(SDHC_8BIT_MODE | SDHC_4BIT_MODE);
	sdWrite(fOS, SDHC_HOST_CTL, 1, on ? hc | SDHC_4BIT_MODE : hc);
}

/* Takes what the controller reports. The interrupt has only masked itself and woken us. */
void SDHCHost::intr()
{
	uint32_t s = sdRead(fOS, SDHC_NINTR_STATUS, 4);
	if (s == 0xffffffff) { fChanged = true; fError |= 0xffff; return; }     /* the controller itself is gone */
	s &= SIGNALS;
	if (!s) return;
	sdWrite(fOS, SDHC_NINTR_STATUS, 4, s);
	if (s & SDHC_CARD_REMOVAL) fChanged = true;
	fStatus |= s & 0xffff;
	fError |= s >> 16;
}

int SDHCHost::waitState(uint32_t mask, uint32_t ms)
{
	uint64_t end = sdNow() + ms * 1000ULL;
	int turns = 0;
	while (sdRead(fOS, SDHC_PRESENT_STATE, 4) & mask) {
		if (!present()) return SD_ENXIO;
		if (sdNow() > end || sdHurry(fOS)) return SD_ETIMEDOUT;
		if (turns++ < 20) sdDelay(10); else sdSleep(1);         /* a busy that stays up must not take the whole CPU */
	}
	return SD_OK;
}

int SDHCHost::waitIntr(uint32_t want, uint32_t ms)
{
	uint64_t t0 = sdNow(), end = t0 + ms * 1000ULL;
	int turns = 0;
	for (;;) {
		uint64_t now = sdNow();                                 /* before the look: a slow thread still sees a late answer */
		intr();
		if (fChanged) return SD_ENXIO;
		/* "Transfer complete" wins over a data timeout in the same moment (Host Controller Specification, 2.2.18). */
		if (fError && !((fStatus & SDHC_TRANSFER_COMPLETE) && fError == SDHC_DATA_TIMEOUT_ERROR))
			return (fError & (SDHC_CMD_TIMEOUT_ERROR | SDHC_DATA_TIMEOUT_ERROR)) ? SD_ETIMEDOUT : SD_EIO;
		if (fStatus & want) { fStatus &= ~want; return SD_OK; }
		if (!present()) { fChanged = true; return SD_ENXIO; }
		if (now > end || sdHurry(fOS)) return SD_ETIMEDOUT;
		if (now - t0 < 20) { sdDelay(2); continue; }            /* most commands are answered by then */
		sdWrite(fOS, SDHC_NINTR_SIGNAL_EN, 4, SIGNALS);
		sdWaitIrq(fOS, 10);
		if (++turns > 64) sdSleep(1);                           /* a state that stays up must not take the whole CPU */
	}
}

int SDHCHost::pio(struct sd_cmd *c)
{
	bool read = (c->flags & SD_CMD_READ) != 0;
	uint32_t enable = read ? SDHC_BUFFER_READ_ENABLE : SDHC_BUFFER_WRITE_ENABLE;
	uint32_t ready = read ? SDHC_BUFFER_READ_READY : SDHC_BUFFER_WRITE_READY;
	uint32_t *p = (uint32_t *)fData;
	for (uint32_t b = 0; b < c->blocks; b++) {
		if (!(sdRead(fOS, SDHC_PRESENT_STATE, 4) & enable)) {
			fStatus &= ~ready;                              /* one left from the block before says nothing */
			if (!(sdRead(fOS, SDHC_PRESENT_STATE, 4) & enable)) {
				int e = waitIntr(ready, 5000);
				if (e) return e;
			}
		}
		for (uint32_t i = 0; i < c->blklen; i += 4) {
			if (read) *p++ = sdRead(fOS, SDHC_DATA, 4);
			else sdWrite(fOS, SDHC_DATA, 4, *p++);
		}
	}
	return waitIntr(SDHC_TRANSFER_COMPLETE, 5000);
}

int SDHCHost::command(struct sd_cmd *c)
{
	uint32_t bytes = c->blklen * c->blocks, mode = 0, command = (c->op & SDHC_COMMAND_INDEX_MASK) << SDHC_COMMAND_INDEX_SHIFT;
	c->stopResp = 0;
	c->resp[0] = c->resp[1] = c->resp[2] = c->resp[3] = 0;
	if (bytes > SDCARD_CHUNK || (c->blklen & 3) || c->blocks > SDHC_BLOCK_COUNT_MAX) return SD_EINVAL;
	if (sdHurry(fOS) || !fEnabled) return SD_ETIMEDOUT;

	if (c->blocks > 1) mode |= SDHC_MULTI_BLOCK_MODE | SDHC_BLOCK_COUNT_ENABLE | SDHC_AUTO_CMD12_ENABLE;
	if (c->flags & SD_CMD_READ) mode |= SDHC_READ_MODE;
	if (bytes) command |= SDHC_DATA_PRESENT_SELECT;
	if (bytes && fDMA) mode |= SDHC_DMA_ENABLE;
	if (c->flags & SD_RSP_136) command |= SDHC_RESP_LEN_136;
	else if (c->flags & SD_RSP_PRESENT) command |= SDHC_RESP_LEN_48;
	if (c->flags & SD_RSP_CRC) command |= SDHC_CRC_CHECK_ENABLE;
	if (c->flags & SD_RSP_IDX) command |= SDHC_INDEX_CHECK_ENABLE;

	/* CMD12 is the one command that may go out while data lines are busy. */
	int e = waitState(SDHC_CMD_INHIBIT_CMD | (c->op == 12 ? 0 : SDHC_CMD_INHIBIT_DAT), 1000);
	if (e) {
		/* A second is enough for any card. Still not free after this: only a whole start helps, and started() says so from now on. */
		freeLines();
		if (e == SD_ETIMEDOUT && !sdHurry(fOS) && (sdRead(fOS, SDHC_PRESENT_STATE, 4) & (SDHC_CMD_INHIBIT_CMD | SDHC_CMD_INHIBIT_DAT))) fEnabled = 0;
		return e;
	}
	intr();
	if (fChanged) { e = SD_ENXIO; goto out; }
	fStatus = fError = 0;

	if (bytes && fDMA) {
		uint32_t left = bytes, pa = (uint32_t)fDataPA, *d = fDesc;
		for (; left; d += 2) {
			uint32_t n = left < SDHC_ADMA_PIECE ? left : SDHC_ADMA_PIECE;
			left -= n;
			d[0] = n << 16 | SDHC_ADMA2_VALID | SDHC_ADMA2_ACT_TRANS | (left ? 0 : SDHC_ADMA2_END);
			d[1] = pa;
			pa += n;
		}
		sdWrite(fOS, SDHC_HOST_CTL, 1, (sdRead(fOS, SDHC_HOST_CTL, 1) & ~SDHC_DMA_SELECT) | SDHC_DMA_SELECT_ADMA32);
		sdWrite(fOS, SDHC_ADMA_SYSTEM_ADDR, 4, (uint32_t)fDescPA);
		if (fVersion >= SDHC_SPEC_V3) sdWrite(fOS, SDHC_ADMA_SYSTEM_ADDR + 4, 4, 0);
		__sync_synchronize();
	}
	if (bytes) {
		sdWrite(fOS, SDHC_BLOCK_SIZE, 2, c->blklen);
		sdWrite(fOS, SDHC_BLOCK_COUNT, 2, c->blocks);
	}
	sdWrite(fOS, SDHC_ARGUMENT, 4, c->arg);
	sdWrite(fOS, SDHC_TRANSFER_MODE, 2, mode);
	sdWrite(fOS, SDHC_COMMAND, 2, command);

	e = waitIntr(SDHC_COMMAND_COMPLETE, 1000);
	if (e) goto out;
	if (c->flags & SD_RSP_136)
		for (int i = 0; i < 4; i++) c->resp[i] = sdRead(fOS, SDHC_RESPONSE + 4 * i, 4);
	else if (c->flags & SD_RSP_PRESENT) c->resp[0] = sdRead(fOS, SDHC_RESPONSE, 4);

	if (bytes) {
		e = fDMA ? waitIntr(SDHC_TRANSFER_COMPLETE, 5000) : pio(c);
		if (!e && c->blocks > 1) c->stopResp = sdRead(fOS, SDHC_RESPONSE + 12, 4);      /* where the controller puts CMD12's answer */
	}
out:
	if (e) freeLines();
	return e;
}

void SDHCHost::idleWait(uint32_t ms)
{
	sdWrite(fOS, SDHC_NINTR_SIGNAL_EN, 4, SDHC_CARD_REMOVAL | SDHC_CARD_INSERTION);
	sdWaitIrq(fOS, ms);
}

bool SDHCHost::interrupted()
{
	uint32_t s = sdRead(fOS, SDHC_NINTR_STATUS, 4);
	if (s == 0xffffffff || !(s & sdRead(fOS, SDHC_NINTR_SIGNAL_EN, 4))) return false;
	sdWrite(fOS, SDHC_NINTR_SIGNAL_EN, 4, 0);
	return true;
}
