/*
 * rtw89_watch.c: does the firmware still live? One that has stopped without an assertion says nothing at all, and rtw89
 * doesn't notice (nor does Linux): beacons still come in, so the network looks fine while nothing goes through.
 *
 * The card fetches commands by itself, so an empty command ring proves nothing. What does: the driver asks for an
 * acknowledgement with every fourth command, and sends several commands a second while associated. How long this firmware
 * leaves commands without a word is learnt as it goes (Linux's traces: 2.4 seconds at most), so that a firmware that is
 * sparing with them isn't taken for dead.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "linux/cam.h"
#include "linux/chan.h"
#include "linux/core.h"
#include "linux/fw.h"
#include "linux/mac.h"
#include "linux/ps.h"

#define SILENT_NS (8 * NSEC_PER_SEC)
#define WORDS_MIN 16		/* messages heard before anything is concluded */
#define COMMANDS_MIN 16		/* commands without any */

static struct { u32 words, unanswered; u8 seq; u64 since, longest; u8 told; bool any, ever; } W;	/* SINCE: the first unanswered command */

void rtw_watch_start(struct ieee80211_hw *hw)
{
	struct rtw89_dev *dev = hw->priv;
	memset(&W, 0, sizeof W);
	W.seq = dev->fw.h2c_seq;
}

static void count(struct rtw89_dev *dev)
{
	u8 n = (u8)(dev->fw.h2c_seq - W.seq);
	if (n && !W.unanswered)
		W.since = rtw_os_now_ns();
	W.unanswered += n;
	W.seq = dev->fw.h2c_seq;
}

/* The number the next command gets, for rtw_address_told(). What the firmware said before counts no more: numbers have eight bits, and
 * after 128 more commands (some ten seconds) an old word would pass for a new one */
u8 rtw_command_number(struct ieee80211_hw *hw)
{
	W.any = false;
	return ((struct rtw89_dev *)hw->priv)->fw.h2c_seq;
}

/* has this firmware ever said that it finished such a change? */
bool rtw_address_speaks(void) { return W.ever; }

/* Has the firmware finished a change of the card's address memory (which of the keys are in use) that was command SINCE or later? */
bool rtw_address_told(u8 since) { return W.any && (u8)(W.told - since) < 128; }

/* The card sends nothing more until it starts anew, whatever it still has. False if it can't be told */
bool rtw_mute(struct ieee80211_hw *hw)
{
	struct rtw89_dev *dev = hw->priv;
	u32 was;
	rtw89_leave_ps_mode(dev);
	return !rtw89_chip_stop_sch_tx(dev, RTW89_MAC_0, &was, RTW89_SCH_TX_SEL_ALL);
}

/* Has the card nothing left to send? Its own word, not a count of its reports */
bool rtw_tx_idle(struct ieee80211_hw *hw)
{
	struct rtw89_dev *dev = hw->priv;
	rtw89_leave_ps_mode(dev);
	return dev->hci.ops->tx_idle(dev);
}
u32 rtw_take_back(struct ieee80211_hw *hw) { struct rtw89_dev *dev = hw->priv; return dev->hci.ops->take_back(dev); }

/* fw.c, with each message of the firmware */
void rtw_firmware_spoke(struct rtw89_dev *dev, const struct sk_buff *c2h)
{
	const struct rtw89_c2h_done_ack *a = (const void *)c2h->data;
	u32 w2;
	if (c2h->len >= 12 && (le32_to_cpu(*(const __le32 *)a) & 0xffff) == (RTW89_C2H_CAT_MAC | RTW89_MAC_C2H_CLASS_INFO << 2 | RTW89_MAC_C2H_FUNC_DONE_ACK << 8)) {
		w2 = le32_to_cpu(a->w2);
		if (le32_get_bits(a->w2, RTW89_C2H_DONE_ACK_W2_CLASS) == H2C_CL_MAC_ADDR_CAM_UPDATE &&
		    le32_get_bits(a->w2, RTW89_C2H_DONE_ACK_W2_FUNC) == H2C_FUNC_MAC_ADDR_CAM_UPD) {
			W.told = (u8)(w2 >> 24);
			W.any = W.ever = true;
		}
	}
	count(dev);
	if (W.unanswered)
		/* no more than SILENT_NS: a PC that stood still for an hour would teach it that this firmware takes an hour */
		W.longest = min_t(u64, max(W.longest, rtw_os_now_ns() - W.since), SILENT_NS);
	W.unanswered = 0;
	W.words++;
}

/* scans go to the firmware as a whole; what is too old for that is of no use here */
bool rtw_firmware_scans(struct ieee80211_hw *hw)
{
	struct rtw89_dev *dev = hw->priv;
	return RTW89_CHK_FW_FEATURE(SCAN_OFFLOAD, &dev->fw);
}

/* every second */
bool rtw_firmware_silent(struct ieee80211_hw *hw)
{
	count(hw->priv);
	return W.words >= WORDS_MIN && W.unanswered >= COMMANDS_MIN && rtw_os_now_ns() - W.since >= max_t(u64, SILENT_NS, 4 * W.longest);
}

/* The card is given up; the caller lets go of the scan or of the station next, and tells the card nothing. In Linux mac80211 keeps both and
 * brings them back after the restart; here they are freed. The rings run on until then, so nothing here may still point at them: a frame
 * that came in afterwards was a panic. As ser_reset_mac_binding() and ser_l2_reset_st_pre_hdl() do it, without a word to the card */
void rtw_given_up(struct ieee80211_hw *hw, struct ieee80211_sta *sta)
{
	struct rtw89_dev *dev = hw->priv;
	struct rtw89_hw_scan_info *scan = &dev->scan_info;
	struct rtw89_pktofld_info *p, *next;
	rtw89_cam_reset_keys(dev);
	for (u32 i = 0; i < RTW89_MAX_MAC_ID_NUM; i++)
		rcu_assign_pointer(dev->assoc_link_on_macid[i], NULL);
	if (sta) {
		rtw89_core_free_sta_pending_ba(dev, sta);
		rtw89_core_free_sta_pending_forbid_ba(dev, sta);
	}
	bitmap_zero(dev->cam_info.ba_cam_map, RTW89_MAX_BA_CAM_NUM);
	dev->total_sta_assoc = 0;
	memset(dev->hal.entity_mgnt.active_roles, 0, sizeof dev->hal.entity_mgnt.active_roles);
	rtw89_entity_init(dev);
	if (scan->scanning_vif) {
		scan->scanning_vif->rtwvif->scan_req = NULL;
		scan->scanning_vif->rtwvif->scan_ies = NULL;
	}
	dev->chip->mac_def->free_chan_list(dev);
	for (int b = 0; b < NUM_NL80211_BANDS; b++) {
		if (!(dev->chip->support_bands & BIT(b)))
			continue;				/* no list */
		list_for_each_entry_safe(p, next, &scan->pkt_list[b], list) {
			rtw89_core_release_bit_map(dev->pkt_offload, p->id);
			list_del(&p->list);
			kfree(p);
		}
	}
	scan->scanning_vif = NULL;
	scan->abort = scan->connected = false;
	scan->delay = 0;
	dev->scanning = false;
}
