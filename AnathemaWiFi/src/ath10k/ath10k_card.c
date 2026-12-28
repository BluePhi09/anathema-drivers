/*
 * ath10k_card.c: what the station code asks a card (../rtw89/rtw89_watch.c has the same for rtw89): does its firmware still live, has it
 * sent everything, is a key gone; and the list of cards this backend takes.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "core.h"
#include "htt.h"
#include "wmi.h"
#include "wmi-ops.h"
#include "pci.h"
#include "ath10k_card.h"

struct device *ath10k_dev;		/* the one card (request_irq in ath10k_80211.h) */

/* ---- the firmware ----
 * ath10k notices by itself when it crashes (it says so) and when it takes no commands (3 s), and starts it anew. But a quiet connection
 * sends none, and a firmware that stands still would never be found: so it is sent an echo every few seconds, as ath10k does at each
 * start. What is left for the station code: ath10k has given up, or its own way out of a crash led nowhere */
#define SILENT_NS (10 * NSEC_PER_SEC)
#define ECHO_NS (5 * NSEC_PER_SEC)
#define ECHO_ID 0x0a51de
static u64 lost_since, echoed;

void rtw_watch_start(struct ieee80211_hw *hw) { (void)hw; lost_since = 0; echoed = rtw_os_now_ns(); }
bool rtw_firmware_scans(struct ieee80211_hw *hw) { return hw->ops->hw_scan != NULL; }
bool rtw_firmware_silent(struct ieee80211_hw *hw)
{
	struct ath10k *ar = hw->priv;
	if (ar->state == ATH10K_STATE_WEDGED)
		return true;
	if (ar->state == ATH10K_STATE_ON && ath10k_pci_read32(ar, FW_INDICATOR_ADDRESS) == 0xffffffff) {
		ath10k_warn(ar, "it answers nothing but ones: the card is gone\n");
		return true;
	}
	/* it named a buffer the driver doesn't know, or one it hadn't filled. ath10k takes no frame any more after that, for good; the card
	 * goes on answering, so nothing else would notice */
	if (ar->state == ATH10K_STATE_ON && ar->htt.rx_confused) {
		ath10k_warn(ar, "the receive ring is out of step: the card is started anew\n");
		return true;
	}
	if (!test_bit(ATH10K_FLAG_CRASH_FLUSH, &ar->dev_flags)) {
		lost_since = 0;
		if (ar->state == ATH10K_STATE_ON)
			napi_schedule(&ar->napi);	/* looks into the queues without being asked: a message interrupt can get lost, and nothing would call for them again */
		if (ar->state == ATH10K_STATE_ON && rtw_os_now_ns() - echoed >= ECHO_NS) {
			echoed = rtw_os_now_ns();
			ath10k_wmi_echo(ar, ECHO_ID);	/* (sleeps while the card owes us answers, 3 s at most, and then starts it anew) */
		}
		return false;
	}
	if (!lost_since)
		lost_since = rtw_os_now_ns();
	return rtw_os_now_ns() - lost_since >= SILENT_NS;
}

/* The station code has given the card up and is about to free the station. ath10k_core_restart() comes here with conf_mutex held: take no lock */
void ath10k_given_up(struct ieee80211_hw *hw)
{
	ath10k_lose_station(hw->priv, ath10k_station());
	ath10k_station_lost();
}

void ath10k_before_start(struct ieee80211_hw *hw)
{
	ath10k_forget_recovery(hw->priv, false);
}
int ath10k_started(struct ieee80211_hw *hw)
{
	struct ath10k *ar = hw->priv;
	ath10k_forget_recovery(ar, true);
	/* one line in the log that names the firmware's part of what we count on: frames in order with their packet numbers looked at */
	if (!test_bit(WMI_SERVICE_RX_FULL_REORDER, ar->wmi.svc_map))
		ath10k_warn(ar, "this firmware does not put received frames in order\n");
	return 0;
}

/* Protected management frames are the firmware's work, and not every one can: the file's list of features says which. Known after the probe */
bool ath10k_protects(void)
{
	struct ath10k *ar = ath10k_dev ? dev_get_drvdata(ath10k_dev) : NULL;
	return ar && test_bit(ATH10K_FW_FEATURE_MFP_SUPPORT, ar->normal_mode_fw.fw_file.fw_features);
}

/* ---- keys: ath10k's set_key() waits for the firmware's word itself ---- */
u8 rtw_command_number(struct ieee80211_hw *hw) { (void)hw; return 0; }
bool rtw_address_speaks(void) { return true; }
bool rtw_address_told(u8 since) { (void)since; return true; }

/* ---- sending ---- */
/* Only used before the card is started anew because it kept frames whose key goes. No command holds back what the card has already: so the
 * key stays in it (false: the station code sends no more commands), and the start that follows resets the chip */
bool rtw_mute(struct ieee80211_hw *hw)
{
	ath10k_given_up(hw);
	return false;
}

/* A frame is on its way until the firmware reports it, so when this says idle nothing is left to take back. A report that never comes keeps
 * its frame, and the station code starts the card anew after 13 s */
bool rtw_tx_idle(struct ieee80211_hw *hw)
{
	struct ath10k *ar = hw->priv;
	struct sk_buff *s;
	int id;
	if (ar->htt.num_pending_tx || !skb_queue_empty(&ar->wmi_mgmt_tx_queue) || !skb_queue_empty(&ar->offchan_tx_queue))
		return false;
	if (test_bit(ATH10K_FW_FEATURE_MGMT_TX_BY_REF, ar->running_fw->fw_file.fw_features))
		idr_for_each_entry(&ar->wmi.mgmt_pending_tx, s, id)
			return false;
	return true;
}
u32 rtw_take_back(struct ieee80211_hw *hw) { (void)hw; return 0; }

/* ---- the cards ---- */
extern struct pci_driver ath10k_pci_driver;
static int probe(struct pci_dev *p, const struct pci_device_id *id)
{
	int ret;
	ath10k_dev = &p->dev;
	ret = ath10k_pci_driver.probe(p, id);
	if (ret)
		ath10k_dev = NULL;
	return ret;
}
static const struct pci_device_id cards[] = { { PCI_DEVICE(0x168c, 0x003e) }, { PCI_DEVICE(0x168c, 0x0041) }, { PCI_DEVICE(0x168c, 0x0042) }, {} };
static void take_away(struct pci_dev *p) { ath10k_pci_driver.remove(p); ath10k_dev = NULL; }
static const struct pci_driver driver = { .name = "ath10k", .id_table = cards, .probe = probe, .remove = take_away };
const struct pci_driver *const ath10k_pci_driver_any = &driver;
