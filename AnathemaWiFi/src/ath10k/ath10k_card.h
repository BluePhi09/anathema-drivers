/* ath10k_card.h: our additions to the driver's files (marked ANX there), and what the OS side gives beyond rtw89's. SPDX-License-Identifier: BSD-3-Clause */
#ifndef ATH10K_CARD_H
#define ATH10K_CARD_H
const u8 *ath10k_os_smbios(size_t *n);		/* the machine's SMBIOS structures (Ath10kBackend.cpp), or NULL */
void ath10k_format(char *to, size_t size, const char *f, va_list ap);
#endif
