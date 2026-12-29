/* rtw88_card.h: our additions to Realtek's files (marked ANX there). SPDX-License-Identifier: BSD-3-Clause */
#ifndef RTW88_CARD_H
#define RTW88_CARD_H
struct rtw_dev; struct ieee80211_hw;
void rtw88_radio_switch(struct ieee80211_hw *hw);	/* mac80211.c, pci.c: has the machine's switch turned the radio off */
void rtw88_command_taken(bool taken);			/* fw.c */
void rtw88_bus(struct rtw_dev *rtwdev, bool on);	/* pci.c: may the card use it */
bool rtw_pci_rings_sent(struct rtw_dev *rtwdev);	/* pci.c: the card has fetched all it was given */
u32 rtw_pci_look_at_rings(struct rtw_dev *rtwdev);	/* pci.c: as if an interrupt had said that all of them sent something; how many frames */
void rtw88_lose_station(struct rtw_dev *rtwdev);	/* main.c: the card is given up: Realtek's code lets go of the station and its queues */
void rtw88_station_lost(void);				/* rtw88_mac.c: so there is none any more */
u32 rtw_tx_report_give_back(struct rtw_dev *rtwdev);	/* tx.c: frames whose report never came go back as lost; how many */
#endif
