/*	$OpenBSD: rtsx.c,v 1.22 2020/02/18 00:06:56 cheloha Exp $	*/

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

/*
 * Realtek RTS52xx/RTL84xx Card Reader driver. Derived from OpenBSD's rtsx.c and rtsx_pci.c.
 * Different here: the interrupt just wakes the slot's thread, which alone takes the status; "transfer OK" is believed only
 * together with the list's own answer in memory and a finished DMA, so one left over from before says nothing; the checksum
 * bits are looked at after good transfers too; CMD12 goes out by hand and its answer reaches the caller; every wait has an end.
 */
#include "rtsx.h"
#include "rtsxreg.h"

#define BIPR_ENDS	(RTSX_TRANS_OK_INT | RTSX_TRANS_FAIL_INT)
#define BIPR_WANT	(BIPR_ENDS | RTSX_SD_INT)
#define R1_ERRORS	0xfdf98000U

const RTSXChip *RTSXHost::find(uint32_t device)
{
	static const RTSXChip chips[] = {
		{ 0x5209, RTSX_F_5209, 0x10, "RTS5209" },
		{ 0x5227, RTSX_F_BOARD, 0x10, "RTS5227" },
		{ 0x5229, RTSX_F_5229, 0x10, "RTS5229" },
		{ 0x522a, RTSX_F_BOARD, 0x10, "RTS522A" },
		{ 0x5249, RTSX_F_5229 | RTSX_F_BOARD, 0x10, "RTS5249" },
		{ 0x525a, RTSX_F_525A | RTSX_F_BOARD, 0x14, "RTS525A" },
		{ 0x5286, 0, 0x10, "RTL8402" },
		{ 0x5287, 0, 0x10, "RTL8411B" },
		{ 0x5289, 0, 0x10, "RTL8411" },
	};
	for (const RTSXChip &c : chips) if (c.id == device) return &c;
	return NULL;
}

void RTSXHost::init(struct sd_os *os, uint32_t flags, uint8_t *data, uint64_t dataPA, uint32_t *list, uint64_t listPA)
{
	fOS = os; fFlags = flags;
	fData = data; fDataPA = dataPA; fList = list; fListPA = listPA;
	fN = fStatus = fLevels = 0;
	fTypeC = fChanged = fGone = fStuck = fUnclean = fPowered = false;
}

int RTSXHost::attach()
{
	if (sdCfgRead(fOS, RTSX_CFG_PCI, 4) & RTSX_CFG_ASIC) { sdLog("no asic"); return SD_ENXIO; }
	/* The chip has 32 address bits and no other way to its data than DMA. */
	if (fDataPA + RTSX_DATA_BYTES > 1ULL << 32 || fListPA + RTSX_LIST_BYTES > 1ULL << 32) return SD_ENXIO;
	return sdRead(fOS, RTSX_BIPR, 4) == 0xffffffff ? SD_ENXIO : SD_OK;
}

/*
 * Until the access that is running has ended. OpenBSD writes the next one over it without a look, which doesn't tell whether the
 * chip takes that. We don't: a chip that never ends one stays silent until it's reset, which sleep (D3) and a restart do.
 */
int RTSXHost::settle(uint8_t *val)
{
	for (uint64_t end = sdNow() + 10000;;) {
		uint64_t now = sdNow();
		uint32_t v = sdRead(fOS, RTSX_HAIMR, 4);
		if (v == 0xffffffff) { fGone = fChanged = true; return SD_ENXIO; }
		if (!(v & RTSX_HAIMR_BUSY)) { fStuck = false; *val = (uint8_t)v; return SD_OK; }
		if (now > end) {
			if (!fStuck && !fHush) sdLog("a register access doesn't end");
			fStuck = true;
			return SD_ETIMEDOUT;
		}
		sdDelay(1);
	}
}

/* One access to the chip's inner registers. */
int RTSXHost::haimr(uint32_t access, uint8_t *val)
{
	int e;
	if (fGone) return SD_ENXIO;
	if (fStuck && (e = settle(val))) return e;
	sdWrite(fOS, RTSX_HAIMR, 4, RTSX_HAIMR_BUSY | access);
	return settle(val);
}

int RTSXHost::read(uint16_t reg, uint8_t *val)
{
	*val = 0;
	return haimr((uint32_t)(reg & 0x3fff) << 16, val);
}

int RTSXHost::write(uint16_t reg, uint8_t mask, uint8_t val)
{
	uint8_t back = 0;
	int e = haimr(RTSX_HAIMR_WRITE | (uint32_t)(reg & 0x3fff) << 16 | (uint32_t)mask << 8 | val, &back);
	return e ? e : back != val ? SD_EIO : SD_OK;
}

int RTSXHost::writePhy(uint8_t reg, uint16_t val)
{
	int e;
	if ((e = write(RTSX_PHY_DATA0, 0xff, (uint8_t)val)) || (e = write(RTSX_PHY_DATA1, 0xff, val >> 8)) ||
	    (e = write(RTSX_PHY_ADDR, 0xff, reg)) || (e = write(RTSX_PHY_RWCTL, 0xff, RTSX_PHY_BUSY | RTSX_PHY_WRITE))) return e;
	for (uint64_t end = sdNow() + 100000;;) {
		uint64_t now = sdNow();
		uint8_t ctl;
		if ((e = read(RTSX_PHY_RWCTL, &ctl))) return e;
		if (!(ctl & RTSX_PHY_BUSY)) return SD_OK;
		if (now > end) return SD_ETIMEDOUT;
		sdDelay(10);
	}
}

/* Every step is tried, the first error is the answer. */
#define STEP(x) do { int e_ = (x); if (e_ && !e) e = e_; } while (0)

int RTSXHost::chipInit()
{
	int e = SD_OK;
	/* Read IC version from dummy register. */
	fTypeC = false;
	if (fFlags & RTSX_F_5229) {
		uint8_t version;
		if ((e = read(RTSX_DUMMY_REG, &version))) return e;
		if ((version & 0x0f) > RTSX_IC_VERSION_D) { if (!fHush) sdLog("unknown ic %02x", version); return SD_ENXIO; }
		fTypeC = (version & 0x0f) == RTSX_IC_VERSION_C;
	}

	/* Enable interrupt write-clear (default is read-clear). */
	if ((e = clear(RTSX_NFTS_TX_CTRL, RTSX_INT_READ_CLR))) return e;
	/* Some makers wire the switches the other way round: without this a writable card is read-only, or an empty slot has a card. */
	if ((fFlags & RTSX_F_BOARD) && !(sdCfgRead(fOS, RTSX_CFG_BOARD, 4) & RTSX_CFG_BOARD_UNSET)) {
		uint32_t w = sdCfgRead(fOS, RTSX_CFG_SWITCHES, 4);
		uint8_t turn = w == 0xffffffff ? 0 : (w & RTSX_CFG_WP_REVERSED ? RTSX_WP_TURN : 0) | (w & RTSX_CFG_CD_REVERSED ? RTSX_CD_TURN : 0);
		if (turn && !fHush) sdLog("switches reversed: %02x", turn);
		if ((e = write(RTSX_PETXCFG_SW, RTSX_WP_TURN | RTSX_CD_TURN, turn))) return e;
	}
	/* Clear any pending interrupts. */
	sdWrite(fOS, RTSX_BIPR, 4, sdRead(fOS, RTSX_BIPR, 4));

	/* Power on SSC clock. */
	if ((e = clear(RTSX_FPDCTL, RTSX_SSC_POWER_DOWN))) return e;
	sdDelay(200);

	/* XXX magic numbers from linux driver */
	if ((e = writePhy(0x00, (fFlags & RTSX_F_5209) ? 0xB966 : 0xBA42))) { if (!fHush) sdLog("cannot write phy register"); return e; }

	STEP(set(RTSX_CLK_DIV, 0x07));
	/* Disable sleep mode. */
	STEP(clear(RTSX_HOST_SLEEP_STATE, RTSX_HOST_ENTER_S1 | RTSX_HOST_ENTER_S3));
	/* Disable card clock. */
	STEP(clear(RTSX_CARD_CLK_EN, RTSX_CARD_CLK_EN_ALL));
	STEP(clear(RTSX_CHANGE_LINK_STATE, RTSX_FORCE_RST_CORE_EN | RTSX_NON_STICKY_RST_N_DBG | 0x04));
	STEP(write(RTSX_SD30_DRIVE_SEL, 0xff, RTSX_SD30_DRIVE_SEL_3V3));
	/* Enable SSC clock. */
	STEP(write(RTSX_SSC_CTL1, 0xff, RTSX_SSC_8X_EN | RTSX_SSC_SEL_4M));
	STEP(write(RTSX_SSC_CTL2, 0xff, 0x12));
	STEP(set(RTSX_CHANGE_LINK_STATE, RTSX_MAC_PHY_RST_N_DBG));
	STEP(set(RTSX_IRQSTAT0, RTSX_LINK_READY_INT));
	STEP(write(RTSX_PERST_GLITCH_WIDTH, 0xff, 0x80));
	/* Set RC oscillator to 400K. */
	STEP(clear(RTSX_RCCTL, RTSX_RCCTL_F_2M));
	/* Request clock by driving CLKREQ pin to zero. */
	STEP(set(RTSX_PETXCFG, RTSX_PETXCFG_CLKREQ_PIN));
	/* Set up LED GPIO. */
	if (fFlags & RTSX_F_5209) {
		STEP(write(RTSX_CARD_GPIO, 0xff, 0x03));
		STEP(write(RTSX_CARD_GPIO_DIR, 0xff, 0x03));
	} else {
		STEP(set(RTSX_GPIO_CTL, RTSX_GPIO_LED_ON));
		/* Switch LDO3318 source from DV33 to 3V3. */
		STEP(clear(RTSX_LDO_PWR_SEL, RTSX_LDO_PWR_SEL_DV33));
		STEP(set(RTSX_LDO_PWR_SEL, RTSX_LDO_PWR_SEL_3V3));
		/* Set default OLT blink period. */
		STEP(set(RTSX_OLT_LED_CTL, RTSX_OLT_LED_PERIOD));
	}
	return e;
}

int RTSXHost::start()
{
	fGone = fStuck = false;
	fStatus = 0;
	/* Whoever had the chip before: no interrupt and no transfer of theirs. */
	sdWrite(fOS, RTSX_BIER, 4, 0);
	sdWrite(fOS, RTSX_HCBCTLR, 4, RTSX_STOP_CMD);
	sdWrite(fOS, RTSX_HDBCTLR, 4, RTSX_STOP_DMA);
	/* An access of theirs, or one of ours from before, may still be running. */
	uint8_t old;
	int e = settle(&old);
	if (e || (e = chipInit())) return e;
	softReset();
	fPowered = true;                                                /* as far as we know */
	e = power(false);
	fChanged = true;
	return e;
}

void RTSXHost::quiet()
{
	sdWrite(fOS, RTSX_BIER, 4, 0);
	softReset();
	(void)power(false);
	sdWrite(fOS, RTSX_BIER, 4, 0);
	(void)sdRead(fOS, RTSX_BIER, 4);
}

/* Prepare for another command. */
void RTSXHost::softReset()
{
	/* Stop command transfer. */
	sdWrite(fOS, RTSX_HCBCTLR, 4, RTSX_STOP_CMD);
	int e = write(RTSX_CARD_STOP, RTSX_SD_STOP | RTSX_SD_CLR_ERR, RTSX_SD_STOP | RTSX_SD_CLR_ERR);
	/* Stop DMA transfer. */
	sdWrite(fOS, RTSX_HDBCTLR, 4, RTSX_STOP_DMA);
	if (!e) e = write(RTSX_DMACTL, RTSX_DMA_RST, RTSX_DMA_RST);
	if (!e) e = write(RTSX_RBCTL, RTSX_RB_FLUSH, RTSX_RB_FLUSH);
	fUnclean = e != 0;
}

bool RTSXHost::answers() { return sdRead(fOS, RTSX_BIPR, 4) != 0xffffffff; }

bool RTSXHost::present()
{
	uint32_t s = sdRead(fOS, RTSX_BIPR, 4);
	return s != 0xffffffff && (s & RTSX_SD_EXIST);
}

bool RTSXHost::writable() { return !(sdRead(fOS, RTSX_BIPR, 4) & RTSX_SD_WRITE_PROTECT); }

bool RTSXHost::cardChanged()
{
	intr();
	bool c = fChanged;
	fChanged = false;
	return c;
}

/*
 * Notice that the meaning of RTSX_PWR_GATE_CTRL changes between RTS5209 and
 * RTS5229. In RTS5209 it is a mask of disabled power gates, while in RTS5229
 * it is a mask of *enabled* gates.
 */
int RTSXHost::powerOff()
{
	int e = SD_OK;
	/* Stop the card clock. */
	STEP(clear(RTSX_CARD_CLK_EN, RTSX_CARD_CLK_EN_ALL));
	STEP(set(RTSX_SD_BUS_STAT, RTSX_SD_CLK_FORCE_STOP));
	/* Disable SD output. */
	STEP(clear(RTSX_CARD_OE, RTSX_CARD_OUTPUT_EN));
	/* Turn off power. */
	if (fFlags & RTSX_F_5209) STEP(set(RTSX_PWR_GATE_CTRL, RTSX_LDO3318_OFF));
	else STEP(clear(RTSX_PWR_GATE_CTRL, RTSX_LDO3318_VCC1 | RTSX_LDO3318_VCC2));
	STEP(set(RTSX_CARD_PWR_CTL, RTSX_SD_PWR_OFF));
	STEP(clear(RTSX_CARD_PWR_CTL, RTSX_PMOS_STRG_800mA));
	/* Disable pull control. */
	STEP(write(RTSX_CARD_PULL_CTL1, 0xff, RTSX_PULL_CTL_DISABLE12));
	STEP(write(RTSX_CARD_PULL_CTL2, 0xff, RTSX_PULL_CTL_DISABLE12));
	STEP(write(RTSX_CARD_PULL_CTL3, 0xff, fTypeC ? RTSX_PULL_CTL_DISABLE3_TYPE_C : RTSX_PULL_CTL_DISABLE3));
	/* The light goes with the card's power. */
	if (fFlags & RTSX_F_5209) {
		STEP(clear(RTSX_CARD_AUTO_BLINK, RTSX_LED_BLINK_EN));
		STEP(write(RTSX_CARD_GPIO, 0xff, RTSX_CARD_GPIO_LED_OFF));
	} else {
		STEP(clear(RTSX_OLT_LED_CTL, RTSX_OLT_LED_AUTOBLINK));
		STEP(clear(RTSX_GPIO_CTL, RTSX_GPIO_LED_ON));
	}
	return e;
}

int RTSXHost::powerOn()
{
	int e = SD_OK;
	if (fFlags & RTSX_F_525A) STEP(write(RTSX_LDO_VCC_CFG1, RTSX_LDO_VCC_TUNE_MASK, RTSX_LDO_VCC_3V3));
	/* Select SD card. */
	STEP(write(RTSX_CARD_SELECT, 0xff, RTSX_SD_MOD_SEL));
	STEP(write(RTSX_CARD_SHARE_MODE, 0xff, RTSX_CARD_SHARE_48_SD));
	STEP(set(RTSX_CARD_CLK_EN, RTSX_SD_CLK_EN));
	/* Enable pull control. */
	STEP(write(RTSX_CARD_PULL_CTL1, 0xff, RTSX_PULL_CTL_ENABLE12));
	STEP(write(RTSX_CARD_PULL_CTL2, 0xff, RTSX_PULL_CTL_ENABLE12));
	STEP(write(RTSX_CARD_PULL_CTL3, 0xff, fTypeC ? RTSX_PULL_CTL_ENABLE3_TYPE_C : RTSX_PULL_CTL_ENABLE3));
	if (e) return e;                                                /* no power for a card that isn't wired up */

	/*
	 * To avoid a current peak, enable card power in two phases with a
	 * delay in between.
	 */

	/* Partial power. From "off" (3): this clears the other bit, OpenBSD's "set 1" leaves it standing until full power. */
	STEP(write(RTSX_CARD_PWR_CTL, RTSX_SD_PWR_MASK, RTSX_SD_PARTIAL_PWR_ON));
	if (fFlags & RTSX_F_5209) STEP(set(RTSX_PWR_GATE_CTRL, RTSX_LDO3318_SUSPEND));
	else STEP(set(RTSX_PWR_GATE_CTRL, RTSX_LDO3318_VCC1));
	if (e) return e;
	sdDelay(200);

	/* Full power. */
	STEP(clear(RTSX_CARD_PWR_CTL, RTSX_SD_PWR_OFF));
	if (fFlags & RTSX_F_5209) STEP(clear(RTSX_PWR_GATE_CTRL, RTSX_LDO3318_OFF));
	else STEP(set(RTSX_PWR_GATE_CTRL, RTSX_LDO3318_VCC2));
	/* Enable SD card output. */
	STEP(write(RTSX_CARD_OE, 0xff, RTSX_SD_OUTPUT_EN));
	/* Blinks by itself while data moves. */
	if (fFlags & RTSX_F_5209) {
		STEP(clear(RTSX_CARD_GPIO, RTSX_CARD_GPIO_LED_OFF));
		STEP(write(RTSX_CARD_AUTO_BLINK, 0xff, RTSX_LED_BLINK_EN | RTSX_LED_BLINK_SPEED));
	} else {
		STEP(set(RTSX_GPIO_CTL, RTSX_GPIO_LED_ON));
		STEP(set(RTSX_OLT_LED_CTL, RTSX_OLT_LED_AUTOBLINK));
	}
	return e;
}

int RTSXHost::power(bool on)
{
	int e;
	if (fPowered) {
		if ((e = powerOff())) return e;
		fPowered = false;
		if (on) sdSleep(20);                                    /* the card forgets everything */
	}
	if (!on) return SD_OK;
	fPowered = true;
	if ((e = powerOn())) {
		if (!powerOff()) fPowered = false;
		return e;
	}
	sdSleep(10);
	return SD_OK;
}

void RTSXHost::width4(bool on) { (void)write(RTSX_SD_CFG1, RTSX_BUS_WIDTH_MASK, on ? RTSX_BUS_WIDTH_4 : RTSX_BUS_WIDTH_1); }

int RTSXHost::clock(uint32_t khz, bool)
{
	/* Round down to a supported frequency. The slow one is a 128th of what the divider gives. */
	bool slow = khz < 25000;
	uint8_t n = slow ? 80 : 100, div = slow ? RTSX_CLK_DIV_8 : khz < 50000 ? RTSX_CLK_DIV_4 : RTSX_CLK_DIV_2;
	int e = SD_OK;
	STEP(write(RTSX_SD_CFG1, RTSX_CLK_DIVIDE_MASK, slow ? RTSX_CLK_DIVIDE_128 : RTSX_CLK_DIVIDE_0));
	/* Enable SD 2.0 mode. */
	STEP(clear(RTSX_SD_CFG1, RTSX_SD_MODE_MASK));

	STEP(set(RTSX_CLK_CTL, RTSX_CLK_LOW_FREQ));
	STEP(write(RTSX_CARD_CLK_SOURCE, 0xff, RTSX_CRC_FIX_CLK | RTSX_SD30_VAR_CLK0 | RTSX_SAMPLE_VAR_CLK1));
	STEP(clear(RTSX_SD_SAMPLE_POINT_CTL, RTSX_SD20_RX_SEL_MASK));
	STEP(write(RTSX_SD_PUSH_POINT_CTL, 0xff, RTSX_SD20_TX_NEG_EDGE));
	STEP(write(RTSX_CLK_DIV, 0xff, div << 4 | 7));
	STEP(clear(RTSX_SSC_CTL1, RTSX_RSTB));
	STEP(clear(RTSX_SSC_CTL2, RTSX_SSC_DEPTH_MASK));
	STEP(write(RTSX_SSC_DIV_N_0, 0xff, n));
	STEP(set(RTSX_SSC_CTL1, RTSX_RSTB));
	sdDelay(100);
	STEP(clear(RTSX_CLK_CTL, RTSX_CLK_LOW_FREQ));
	return e;
}

/* Append a properly encoded host command to the host command buffer. */
void RTSXHost::add(uint32_t kind, uint16_t reg, uint8_t mask, uint8_t val)
{
	fList[fN++] = kind << 30 | (uint32_t)(reg & 0x3fff) << 16 | (uint32_t)mask << 8 | val;
}

/* Tell the chip where the command buffer is and run the commands. */
void RTSXHost::send()
{
	fStatus = 0;
	__sync_synchronize();
	sdWrite(fOS, RTSX_HCBAR, 4, (uint32_t)fListPA);
	sdWrite(fOS, RTSX_HCBCTLR, 4, (fN * 4) | RTSX_START_CMD | RTSX_HW_AUTO_RSP);
}

/* Takes what the chip reports. The interrupt has only masked itself and woken us. */
void RTSXHost::intr()
{
	uint32_t s = fLevels = sdRead(fOS, RTSX_BIPR, 4);
	if (s == 0xffffffff) { fLevels = 0; fGone = fChanged = true; return; }  /* the reader itself is gone */
	if (s & BIPR_WANT) sdWrite(fOS, RTSX_BIPR, 4, s & BIPR_WANT);
	if (s & RTSX_SD_INT) fChanged = true;
	fStatus |= s & BIPR_ENDS;
}

/*
 * "OK" has come: does it belong to our list? The chip writes the answers over the list's beginning, first the value that ended
 * the list's check. Our first entries never have those bits. Data is in memory only when the DMA has ended as well.
 */
bool RTSXHost::finished(uint8_t want, bool data)
{
	__sync_synchronize();
	if ((*(volatile uint8_t *)fList & want) != want) return false;
	if (!data) return true;
	uint8_t irq, dma;
	if (read(RTSX_IRQSTAT0, &irq) || read(RTSX_DMACTL, &dma)) return false;
	return (irq & RTSX_DMA_DONE_INT) || !(dma & RTSX_DMA_BUSY);
}

int RTSXHost::wait(uint8_t want, bool data, uint32_t ms)
{
	uint64_t t0 = sdNow(), end = t0 + ms * 1000ULL;
	int turns = 0;
	for (;;) {
		uint64_t now = sdNow();                                 /* before the look: a slow thread still sees a late answer */
		intr();
		if (!(fLevels & RTSX_SD_EXIST)) fChanged = true;
		if (fChanged) return SD_ENXIO;
		if (fStatus & RTSX_TRANS_FAIL_INT) {
			uint8_t stat2;
			return !read(RTSX_SD_STAT2, &stat2) && (stat2 & RTSX_SD_RSP_80CLK_TIMEOUT) ? SD_ETIMEDOUT : SD_EIO;
		}
		if ((fStatus & RTSX_TRANS_OK_INT) && finished(want, data)) return SD_OK;
		if (now > end || sdHurry(fOS)) {
			if (fStatus) sdLog("ended, but not finished: list 0x%02x", fList[0] & 0xff);
			return SD_ETIMEDOUT;
		}
		if (now - t0 < 20) { sdDelay(2); continue; }            /* most commands are answered by then */
		sdWrite(fOS, RTSX_BIER, 4, BIPR_WANT);
		/* Whether the chip announces what came before it was asked to, nobody has written down. */
		if (!(sdRead(fOS, RTSX_BIPR, 4) & BIPR_WANT)) sdWaitIrq(fOS, 10);
		if (++turns > 64) sdSleep(1);                           /* a state that stays up must not take the whole CPU */
	}
}

/* A command and its answer, no data. */
int RTSXHost::exchange(uint32_t op, uint32_t arg, uint32_t flags, uint32_t *resp)
{
	uint8_t kind = !(flags & SD_RSP_PRESENT) ? RTSX_SD_RSP_TYPE_R0 : (flags & SD_RSP_136) ? RTSX_SD_RSP_TYPE_R2 :
	    !(flags & SD_RSP_CRC) ? RTSX_SD_RSP_TYPE_R3 : op == 7 || op == 12 ? RTSX_SD_RSP_TYPE_R1B : RTSX_SD_RSP_TYPE_R1;
	const uint8_t want = RTSX_SD_TRANSFER_END | RTSX_SD_STAT_IDLE;
	const uint8_t *b = (const uint8_t *)fList;

	fN = 0;
	/* Queue command to set response type. First, because of finished(). */
	add(RTSX_WRITE_REG_CMD, RTSX_SD_CFG2, 0xff, kind);
	/* Queue commands to set SD command index and argument. */
	add(RTSX_WRITE_REG_CMD, RTSX_SD_CMD0, 0xff, 0x40 | op);
	for (int i = 0; i < 4; i++) add(RTSX_WRITE_REG_CMD, RTSX_SD_CMD1 + i, 0xff, (uint8_t)(arg >> (24 - 8 * i)));
	/* Use the ping-pong buffer for commands which do not transfer data. */
	add(RTSX_WRITE_REG_CMD, RTSX_CARD_DATA_SOURCE, 0x01, RTSX_PINGPONG_BUFFER);
	/* Queue commands to perform SD transfer. */
	add(RTSX_WRITE_REG_CMD, RTSX_SD_TRANSFER, 0xff, RTSX_TM_CMD_RSP | RTSX_SD_TRANSFER_START);
	add(RTSX_CHECK_REG_CMD, RTSX_SD_TRANSFER, want, want);
	/* Queue commands to read back card status response. */
	if (flags & SD_RSP_136) for (int i = 15; i > 0; i--) add(RTSX_READ_REG_CMD, RTSX_PPBUF_BASE2 + i, 0, 0);
	else if (flags & SD_RSP_PRESENT) for (int i = 0; i < 5; i++) add(RTSX_READ_REG_CMD, RTSX_SD_CMD0 + i, 0, 0);
	send();
	int e = wait(want, false, op == 12 ? 2000 : 1000);              /* CMD12 lasts until the card has written */
	if (e) return e;

	/* Byte 0 is the check's, then what we read. */
	if (flags & SD_RSP_136) for (int i = 0; i < 15; i++) resp[i / 4] |= (uint32_t)b[1 + i] << 8 * (i % 4);
	else if (flags & SD_RSP_PRESENT) {
		if ((flags & SD_RSP_IDX) && (b[1] & 0x3f) != op) return SD_EIO;         /* another command's answer */
		resp[0] = (uint32_t)b[2] << 24 | b[3] << 16 | b[4] << 8 | b[5];
	}
	return SD_OK;
}

/* The data of a command that has been answered already. */
int RTSXHost::move(struct sd_cmd *c)
{
	bool in = (c->flags & SD_CMD_READ) != 0;
	uint32_t bytes = c->blklen * c->blocks;

	fN = 0;
	/* Configure DMA transfer mode parameters. */
	add(RTSX_WRITE_REG_CMD, RTSX_SD_CFG2, 0xff, RTSX_SD_NO_CHECK_WAIT_CRC_TO | RTSX_SD_CHECK_CRC16 | RTSX_SD_NO_WAIT_BUSY_END |
	    RTSX_SD_RSP_LEN_0 | (in ? RTSX_SD_CALCULATE_CRC7 | RTSX_SD_CHECK_CRC7 : RTSX_SD_NO_CALCULATE_CRC7 | RTSX_SD_NO_CHECK_CRC7));
	/* Queue commands to configure data transfer size. */
	add(RTSX_WRITE_REG_CMD, RTSX_SD_BYTE_CNT_L, 0xff, (uint8_t)c->blklen);
	add(RTSX_WRITE_REG_CMD, RTSX_SD_BYTE_CNT_H, 0xff, (uint8_t)(c->blklen >> 8));
	add(RTSX_WRITE_REG_CMD, RTSX_SD_BLOCK_CNT_L, 0xff, (uint8_t)c->blocks);
	add(RTSX_WRITE_REG_CMD, RTSX_SD_BLOCK_CNT_H, 0xff, (uint8_t)(c->blocks >> 8));
	/* Use the DMA ring buffer for commands which transfer data. */
	add(RTSX_WRITE_REG_CMD, RTSX_CARD_DATA_SOURCE, 0x01, RTSX_RING_BUFFER);
	/* Configure DMA controller. */
	add(RTSX_WRITE_REG_CMD, RTSX_IRQSTAT0, RTSX_DMA_DONE_INT, RTSX_DMA_DONE_INT);
	add(RTSX_WRITE_REG_CMD, RTSX_DMATC3, 0xff, (uint8_t)(bytes >> 24));
	add(RTSX_WRITE_REG_CMD, RTSX_DMATC2, 0xff, (uint8_t)(bytes >> 16));
	add(RTSX_WRITE_REG_CMD, RTSX_DMATC1, 0xff, (uint8_t)(bytes >> 8));
	add(RTSX_WRITE_REG_CMD, RTSX_DMATC0, 0xff, (uint8_t)bytes);
	add(RTSX_WRITE_REG_CMD, RTSX_DMACTL, 0x03 | RTSX_DMA_PACK_SIZE_MASK,
	    (in ? RTSX_DMA_DIR_FROM_CARD : RTSX_DMA_DIR_TO_CARD) | RTSX_DMA_EN | RTSX_DMA_512);
	/* AUTO_READ3 and AUTO_WRITE3 assume that the command has been sent and answered, and leave CMD12 to us. */
	add(RTSX_WRITE_REG_CMD, RTSX_SD_TRANSFER, 0xff, (in ? RTSX_TM_AUTO_READ3 : RTSX_TM_AUTO_WRITE3) | RTSX_SD_TRANSFER_START);
	add(RTSX_CHECK_REG_CMD, RTSX_SD_TRANSFER, RTSX_SD_TRANSFER_END, RTSX_SD_TRANSFER_END);
	send();
	/* Tell the chip where the data buffer is and run the transfer. */
	sdWrite(fOS, RTSX_HDBAR, 4, (uint32_t)fDataPA);
	sdWrite(fOS, RTSX_HDBCTLR, 4, RTSX_TRIG_DMA | (in ? RTSX_DMA_READ : 0) | bytes);

	int e = wait(RTSX_SD_TRANSFER_END, true, 5000);
	if (e) return e;
	uint8_t stat1;
	if ((e = read(RTSX_SD_STAT1, &stat1))) return e;
	return (stat1 & (in ? RTSX_SD_CRC16_ERR : RTSX_SD_CRC_WRITE_ERR)) ? SD_EIO : SD_OK;
}

int RTSXHost::command(struct sd_cmd *c)
{
	/* The last error may still stand when a register access hung: no transfer over it, it would run into a timeout of seconds each. */
	if (fUnclean) softReset();
	if (fUnclean) return fGone ? SD_ENXIO : SD_ETIMEDOUT;
	uint32_t bytes = c->blklen * c->blocks, stop[4] = {};
	c->stopResp = 0;
	c->resp[0] = c->resp[1] = c->resp[2] = c->resp[3] = 0;
	if (bytes > RTSX_DATA_BYTES || c->blklen > 512 || c->op > 63) return SD_EINVAL;
	if (sdHurry(fOS)) return SD_ETIMEDOUT;

	intr();
	if (!(fLevels & RTSX_SD_EXIST)) fChanged = true;
	if (fChanged) return SD_ENXIO;

	int e = exchange(c->op, c->arg, c->flags, c->resp);
	/* A card that refuses the command sends no data and takes none. */
	if (!e && bytes && (c->resp[0] & R1_ERRORS)) return SD_EIO;
	if (!e && bytes) {
		e = move(c);
		if (!e && c->blocks > 1) {
			e = exchange(12, 0, SD_R1, stop);
			c->stopResp = stop[0];
		}
	}
	if (e) softReset();
	return e;
}

void RTSXHost::idleWait(uint32_t ms)
{
	sdWrite(fOS, RTSX_BIER, 4, RTSX_SD_INT);
	uint32_t s = sdRead(fOS, RTSX_BIPR, 4);
	if (s == 0xffffffff || !(s & RTSX_SD_INT)) sdWaitIrq(fOS, ms);
}

bool RTSXHost::interrupted()
{
	uint32_t s = sdRead(fOS, RTSX_BIPR, 4);
	if (s == 0xffffffff || !(s & BIPR_WANT & sdRead(fOS, RTSX_BIER, 4))) return false;
	sdWrite(fOS, RTSX_BIER, 4, 0);
	return true;
}
