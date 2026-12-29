/*
 * rtw88_card.c: what the station code asks a card (../rtw89/rtw89_watch.c has the same for rtw89): does its firmware still live, has it
 * sent everything, is a key gone; and the list of cards this backend takes.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "linux/main.h"
#include "linux/pci.h"
#include "linux/ps.h"
#include "linux/reg.h"
#include "linux/tx.h"
#include "rtw88_card.h"

/* (their headers can't be read together) */
extern const struct rtw_chip_info rtw8723b_hw_spec, rtw8723d_hw_spec, rtw8821c_hw_spec, rtw8822b_hw_spec, rtw8822c_hw_spec;

/* ---- complaints: so many at once, then one in a while ---- */
#define SAY_MOST 20
#define SAY_AGAIN_NS (30 * NSEC_PER_SEC)
bool rtw88_may_say(void)
{
	static u32 said, unsaid; static u64 since;		/* (counts, nothing hangs on them) */
	u64 now = rtw_os_now_ns(), more = (now - since) / SAY_AGAIN_NS;
	if (more) {
		said -= min_t(u64, said, more);
		since = now;
	}
	if (said >= SAY_MOST) {
		unsaid++;
		return false;
	}
	said++;
	if (unsaid)
		rtw_os_log(RTW_LOG_NAME ": %u more complaints were left out\n", unsaid);
	unsaid = 0;
	return true;
}

/* ---- the firmware ----
 * It takes each command out of a mailbox of four and clears its bit, and Realtek's code waits for that. While associated there is one every
 * two seconds at least (the signal strength): a firmware that takes none for this long is dead */
#define SILENT_NS (8 * NSEC_PER_SEC)
#define COMMANDS_MIN 4
static struct { u32 failed; u64 since; } W;

void rtw_watch_start(struct ieee80211_hw *hw) { (void)hw; memset(&W, 0, sizeof W); }

/* fw.c, after each command */
void rtw88_command_taken(bool taken)
{
	if (taken)
		W.failed = 0;
	else if (!W.failed++)
		W.since = rtw_os_now_ns();
}
/* From here on the station code only throws things away: it frees the station without a word to the driver, whose list of queues with
 * something to send and whose work every two seconds would go on with it */
void rtw88_given_up(struct ieee80211_hw *hw)
{
	struct rtw_dev *dev = hw->priv;
	mutex_lock(&dev->mutex);
	rtw88_lose_station(dev);
	mutex_unlock(&dev->mutex);
}
bool rtw_firmware_silent(struct ieee80211_hw *hw)
{
	return W.failed >= COMMANDS_MIN && rtw_os_now_ns() - W.since >= SILENT_NS;
}

/* ---- the machine's radio switch: a pin of the RTL8723BE (the others are not known to have one here). High: the radio may be on ---- */
#define SWITCH_LEVEL 0x60
#define SWITCH_OUTPUT 0x62
#define SWITCH_PIN BIT(1)
void rtw88_radio_switch(struct ieee80211_hw *hw)
{
	struct rtw_dev *dev = hw->priv;
	u8 pins;
	if (dev->chip->id != RTW_CHIP_TYPE_8723B || rtw_hci_type(dev) != RTW_HCI_TYPE_PCIE)
		return;
	if (rtw_read32(dev, SWITCH_LEVEL) == ~0u)
		return;					/* the card is gone */
	if (rtw_read8(dev, SWITCH_OUTPUT) & SWITCH_PIN)
		rtw_write8_clr(dev, SWITCH_OUTPUT, SWITCH_PIN);
	pins = rtw_read8(dev, SWITCH_LEVEL);
	/* one wrong answer must not end the connection */
	for (int i = 0; i < 4; i++) {
		udelay(10);
		if ((rtw_read8(dev, SWITCH_LEVEL) ^ pins) & SWITCH_PIN)
			return;
	}
	wiphy_rfkill_set_hw_state(hw->wiphy, !(pins & SWITCH_PIN));
}

/* ---- keys: this card has them in a memory the host writes itself, no command of the firmware ---- */
#define CAM_CMD 0x670			/* reg.h: RTW_SEC_CMD_REG; bit 31 is set until the card has done it */
static struct rtw_dev *asked;
u8 rtw_command_number(struct ieee80211_hw *hw) { asked = hw->priv; return 0; }
bool rtw_address_speaks(void) { return true; }
bool rtw_firmware_scans(struct ieee80211_hw *hw) { return hw->ops->hw_scan != NULL; }
bool rtw_address_told(u8 since) { (void)since; return asked && !(rtw_read32(asked, CAM_CMD) & BIT(31)); }

/* ---- sending ---- */
/* Only used before the card is started anew, which lets it send again. False if it can't be told */
bool rtw_mute(struct ieee80211_hw *hw)
{
	struct rtw_dev *dev = hw->priv;
	bool there;
	mutex_lock(&dev->mutex);
	rtw_leave_lps_deep(dev);
	rtw_write8(dev, REG_TXPAUSE, 0xff);
	there = rtw_read8(dev, REG_TXPAUSE) == 0xff && rtw_read32(dev, REG_SYS_CFG1) != 0xffffffff;
	mutex_unlock(&dev->mutex);
	if (!there)
		rtw88_given_up(hw);
	return there;
}

/* has the card nothing left to send? Its rings and then the packet memory behind them */
bool rtw_tx_idle(struct ieee80211_hw *hw)
{
	struct rtw_dev *dev = hw->priv;
	const struct rtw_prioq_addrs *a = dev->chip->prioq_addrs;
	bool idle;
	mutex_lock(&dev->mutex);
	rtw_leave_lps_deep(dev);
	idle = rtw_pci_rings_sent(dev);
	for (int q = 0; q < RTW_DMA_MAPPING_MAX && idle; q++) {
		if (!a->prio[q].rsvd)
			continue;
		if (a->wsize)
			idle = rtw_read16(dev, a->prio[q].rsvd) == rtw_read16(dev, a->prio[q].avail);
		else
			idle = rtw_read8(dev, a->prio[q].rsvd) == rtw_read8(dev, a->prio[q].avail);
	}
	mutex_unlock(&dev->mutex);
	return idle;
}
u32 rtw_take_back(struct ieee80211_hw *hw)
{
	struct rtw_dev *dev = hw->priv;
	u32 n;
	mutex_lock(&dev->mutex);
	rtw_leave_lps_deep(dev);
	n = rtw_pci_look_at_rings(dev);
	mutex_unlock(&dev->mutex);
	return n + rtw_tx_report_give_back(dev);
}

/* ---- the cards ---- */
#define CARD(id, chip) { PCI_DEVICE(PCI_VENDOR_ID_REALTEK, id), .driver_data = (kernel_ulong_t)&chip }
static const struct pci_device_id cards[] = {
	CARD(0xb821, rtw8821c_hw_spec), CARD(0xc821, rtw8821c_hw_spec), CARD(0xb822, rtw8822b_hw_spec),
	CARD(0xc822, rtw8822c_hw_spec), CARD(0xc82f, rtw8822c_hw_spec), CARD(0xd723, rtw8723d_hw_spec), CARD(0xb723, rtw8723b_hw_spec), {}
};
static const struct pci_driver driver = {
	.name = "rtw88", .id_table = cards, .probe = rtw_pci_probe, .remove = rtw_pci_remove, .driver.pm = &rtw_pm_ops, .shutdown = rtw_pci_shutdown,
};
const struct pci_driver *const rtw88_pci_driver_any = &driver;
