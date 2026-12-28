/* SPDX-License-Identifier: BSD-3-Clause AND ISC */
/*
 * The 7000 family (Wireless-AC 7260, 3160, 7265) as far as it differs from the 8000 family in IwlGen8000.inc, after
 * OpenBSD if_iwm.c 1.419 (ISC; its notice is in iwl_gen1.h): the APMG power block, one CPU whose firmware is loaded
 * without a secure boot, the shorter ALIVE notices. NEVER RUN ON A REAL CARD: off without boot-arg anxwifi_7000=1.
 *
 * Copyright (c) 2026 the Anathema project.
 */

/* ---- the MAC held awake --------------------------------------------------------------------------------------- */

/* The other families may let the MAC go after each register access. Here a command holds it until its answer, while the
 * interrupt side and other threads reach for registers: the request goes away with the last who needs it. */
bool IwlGen1Backend::grabNic()
{
	if (!nicLock)
		return IwlBackend::grabNic();
	IOSimpleLockLock(nicLock);
	nicHold++;
	setBit(CSR_GP_CNTRL, CSR_GP_CNTRL_REG_FLAG_MAC_ACCESS_REQ);
	IOSimpleLockUnlock(nicLock);
	if (poll(CSR_GP_CNTRL, CSR_GP_CNTRL_REG_FLAG_MAC_CLOCK_READY, CSR_GP_CNTRL_REG_FLAG_MAC_CLOCK_READY, 15000))
		return true;
	releaseNic();
	return false;
}

void IwlGen1Backend::releaseNic()
{
	if (!nicLock) {
		IwlBackend::releaseNic();
		return;
	}
	IOSimpleLockLock(nicLock);
	if (nicHold)
		nicHold--;
	if (!nicHold)
		IwlBackend::releaseNic();
	IOSimpleLockUnlock(nicLock);
}

/* ---- power ----------------------------------------------------------------------------------------------------- */

/* iwm_apm_init, after the MAC clock runs */
void IwlGen1Backend::apmgStart()
{
	if (oscCard()) {
		/* the oscillator goes on in the link's low power states; the reads around it are the delay it wants */
		rdPrph(OSC_CLK);
		rdPrph(OSC_CLK);
		setPrph(OSC_CLK, OSC_CLK_FORCE_CONTROL, 0);
		rdPrph(OSC_CLK);
		rdPrph(OSC_CLK);
	}
	wrPrph(APMG_CLK_EN_REG, APMG_CLK_VAL_DMA_CLK_RQT);
	IODelay(20);
	setPrph(APMG_PCIDEV_STT_REG, APMG_PCIDEV_STT_VAL_L1_ACT_DIS, 0);
	wrPrph(APMG_RTC_INT_STT_REG, APMG_RTC_INT_STT_RFKILL);
	setPrph(APMG_PS_CTRL_REG, 0, APMG_PS_CTRL_MSK_PWR_SRC);         /* iwm_nic_init: from VMAIN */
}

/* iwm_stop_device: with the DMA channels at rest */
void IwlGen1Backend::apmgStop()
{
	wrPrph(APMG_CLK_DIS_REG, APMG_CLK_VAL_DMA_CLK_RQT);
	IODelay(5);
}

/* ---- firmware load --------------------------------------------------------------------------------------------- */

/* iwm_load_firmware_7000: one section after another up to the separator, then the CPU is let go */
bool IwlGen1Backend::loadImage7000(const FwSec *sec, unsigned n)
{
	unsigned done = 0;
	for (; done < n && sec[done].addr != IWL_SEP_CPU1_CPU2 && sec[done].addr != IWL_SEP_PAGING; done++)
		for (uint32_t o = 0; o < sec[done].len; o += kFwBounce)
			if (!loadChunk(sec[done].addr + o, sec[done].data + o,
			    sec[done].len - o < kFwBounce ? sec[done].len - o : (uint32_t)kFwBounce))
				return false;
	if (!done) {
		LOG("%s: an image without sections", fwName);
		return false;
	}
	setIntMask(CSR_INI_SET_MASK);
	wr(CSR_RESET, 0);
	return true;
}

/* The three forms of the notice that iwm_rx_pkt tells apart, by their length. The scheduler's memory and the first error
 * table are at the same place in all of them. */
void IwlGen1Backend::alive7000(const uint8_t *p, uint32_t n)
{
	uint32_t umac;
	if (n == ALIVE_RESP_V1_LEN)
		umac = 0;
	else if (n == ALIVE_RESP_V2_LEN)
		umac = le32(p + 56);
	else if (n == ALIVE_RESP_V3_LEN)
		umac = le32(p + 60);
	else {
		LOG("firmware ALIVE of %u bytes: no form of it that is known", n);
		post(EV_FW_ERROR);
		return;
	}
	if (le16(p) != IWL_ALIVE_STATUS_OK) {
		LOG("firmware ALIVE with bad status 0x%04x", le16(p));
		post(EV_FW_ERROR);
		return;
	}
	if (n == ALIVE_RESP_V3_LEN)
		LOG("firmware ALIVE (%u.%u, %u bytes)", le32(p + 8), le32(p + 4), n);
	else
		LOG("firmware ALIVE (%u.%u, %u bytes)", p[5], p[4], n);
	lmacErrTable = le32(p + 20);
	umacErrTable = umac;
	aliveScd = le32(p + 40);
	alive = true;
	post(EV_ALIVE);
}
