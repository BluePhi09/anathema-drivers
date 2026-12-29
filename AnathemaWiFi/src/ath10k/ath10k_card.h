/* ath10k_card.h: our additions to the driver's files (marked ANX there), what passes between our own files, and what the OS side gives beyond
 * rtw89's. SPDX-License-Identifier: BSD-3-Clause */
#ifndef ATH10K_CARD_H
#define ATH10K_CARD_H
const u8 *ath10k_os_smbios(size_t *n);		/* the machine's SMBIOS structures (Ath10kBackend.cpp), or NULL */
void ath10k_format(char *to, size_t size, const char *f, va_list ap);

/* ath10k_card.c */
void ath10k_before_start(struct ieee80211_hw *hw);
int ath10k_started(struct ieee80211_hw *hw);
bool ath10k_protects(void);			/* the firmware seals and opens protected management frames */
/* ath10k_mac.c */
struct ath10k_mac_count { u32 refused, torn, amsdu, rx_sessions; };	/* frames thrown away, A-MSDUs that came incomplete, and whole */
const struct ath10k_mac_count *ath10k_mac_counts(void);
void ath10k_station_lost(void);
/* ath10k_sta.c: what the beacon of the network said */
void ath10k_network_told(struct ieee80211_bss_conf *c);

/* athk/ath10k/mac.c */
struct ath10k;
void ath10k_lose_station(struct ath10k *ar, struct ieee80211_sta *sta);
void ath10k_forget_recovery(struct ath10k *ar, bool worked);
#endif
