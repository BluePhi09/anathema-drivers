/* rtw88_card.h: our additions to Realtek's files (marked ANX there). SPDX-License-Identifier: BSD-3-Clause */
#ifndef RTW88_CARD_H
#define RTW88_CARD_H
struct rtw_dev;
void rtw88_command_taken(bool taken);			/* fw.c */
void rtw88_bus(struct rtw_dev *rtwdev, bool on);	/* pci.c: may the card use it */
bool rtw_pci_rings_sent(struct rtw_dev *rtwdev);	/* pci.c: the card has fetched all it was given */
void rtw_pci_look_at_rings(struct rtw_dev *rtwdev);	/* pci.c: as if an interrupt had said that all of them sent something */
u32 rtw_tx_report_give_back(struct rtw_dev *rtwdev);	/* tx.c: frames whose report never came go back as lost; how many */
#endif
